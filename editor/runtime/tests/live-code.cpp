// SYNTHETIC tests for the live-code protocol and LiveCodeWriter against a fake backend. Not
// live-engine proof: the real backend (gmlrt::ApplyLive/RevertLive) is exercised on DELTARUNE (VM)
// and Dwarf Eats Mountain (YYC) by editor/tests/live/apply-live.cjs.
#include "../source/LiveCode.hpp"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>
using namespace RunnerEditor;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
struct FakeBackend final : LiveBackend {
    bool ready = true; std::string readyError, applyError;
    int next = 0; std::map<int, std::string> active; std::vector<int> reverted; size_t applies = 0;
    bool Ready(std::string& err) override { if (!ready) err = readyError; return ready; }
    int Apply(const std::string& target, const std::string& source, std::string& err) override {
        ++applies;
        if (!applyError.empty()) { err = applyError; return 0; }
        if (source.find("syntax error") != std::string::npos) { err = "compile failed: Unexpected token around line 3, column 7"; return 0; }
        active[++next] = target; return next;
    }
    bool Revert(int id, std::string& err) override {
        if (!active.erase(id)) { err = "no such replacement"; return false; }
        reverted.push_back(id); return true;
    }
};
static const std::string N(32, 'a');
static LiveRequest Req(const std::string& line) { LiveRequest q; CHECK(ParseLiveRequest(line, q)); return q; }
static bool Has(const std::string& json, const char* text) { return json.find(text) != std::string::npos; }
int main() {
    // Parser: strict grammar, bounded fields, percent-decoding.
    LiveRequest q;
    CHECK(ParseLiveRequest("session\n", q) && q.op == LiveOp::Session);
    CHECK(ParseLiveRequest("apply " + N + " r-1 =gml_Script_scr_x =return%20argument0%3B%0A\n", q));
    CHECK(q.op == LiveOp::Apply && q.target == "gml_Script_scr_x" && q.source == "return argument0;\n" && q.requestId == "r-1");
    CHECK(ParseLiveRequest("revert " + N + " r-2 7\n", q) && q.op == LiveOp::Revert && q.id == 7);
    for (const std::string& bad : std::vector<std::string>{"session extra\n", "session", "apply " + N + " r =t\n", "apply " + N + " r == =x\n",
            "apply " + N + " r =t =a b\n", "apply " + N + " r =t =%00\n", "apply " + N + " r =t =%G0\n", "apply " + N + " r =t =x\r\n",
            "revert " + N + " r 0\n", "revert " + N + " r -1\n", "revert " + N + " r 1x\n", "eval " + N + " r =x\n",
            "heartbeat " + std::string(31, 'a') + " r\n", "heartbeat " + N + " r_1\n", "apply " + N + " r =" + std::string(257, 't') + " =x\n",
            "apply " + N + " r =t =" + std::string(LiveSourceMax + 1, 'x') + "\n"})
        CHECK(!ParseLiveRequest(bad, q));
    CHECK(ParseLiveRequest("apply " + N + " r =t =" + std::string(LiveSourceMax, 'x') + "\n", q) && q.source.size() == LiveSourceMax);

    FakeBackend fake; LiveCodeWriter w(N, fake);
    uint64_t now = 100000;
    // Session reports readiness; the nonce guards every other call.
    auto r = w.Handle(RunnerType::VM, Req("session\n"), now);
    CHECK(r.liveCode && r.nonce == N && Has(EncodeLiveResponse(r), "\"runnerType\":\"vm\""));
    r = w.Handle(RunnerType::VM, Req("apply " + std::string(32, 'b') + " s1 =t =x\n"), now);
    CHECK(!r.applied && r.code == "session" && fake.applies == 0);

    // Apply, duplicate request ID (never re-applied), status reconciliation.
    r = w.Handle(RunnerType::VM, Req("apply " + N + " a1 =gml_Object_obj_x_Step_0 =x%2B%3D1%3B\n"), now);
    CHECK(r.applied && r.id == 1 && fake.active[1] == "gml_Object_obj_x_Step_0" && w.Active() == 1);
    r = w.Handle(RunnerType::VM, Req("apply " + N + " a1 =gml_Object_obj_x_Step_0 =x%2B%3D1%3B\n"), now);
    CHECK(r.applied && r.duplicate && r.id == 1 && fake.applies == 1);
    r = w.Handle(RunnerType::VM, Req("status " + N + " a1\n"), now);
    CHECK(r.op == LiveOp::Status && r.applied && r.id == 1);
    r = w.Handle(RunnerType::VM, Req("status " + N + " never\n"), now);
    CHECK(r.unknown && r.code == "notFound" && Has(EncodeLiveResponse(r), "\"outcome\":\"unknown\""));

    // Compile errors come back with their line; a long error is cut to fit the reply, on a UTF-8 boundary.
    r = w.Handle(RunnerType::VM, Req("apply " + N + " a2 =t =syntax%20error\n"), now);
    CHECK(!r.applied && r.code == "apply" && Has(r.error, "around line 3") && w.Active() == 1);
    fake.applyError = std::string(LiveErrorMax - 1, 'e') + "\xC3\xA9" + std::string(5000, 'e');
    r = w.Handle(RunnerType::YYC, Req("apply " + N + " a3 =t =x\n"), now);
    auto json = EncodeLiveResponse(r);
    CHECK(!json.empty() && json.size() <= LiveMaxResponse && Has(json, "[...]") && !Has(json, "\xC3\"") && Has(json, "\"runnerType\":\"yyc\""));
    fake.applyError.clear();

    // Revert only what this session applied; a second revert of the same ID is refused.
    fake.active[100000] = "someone else's"; // another plugin's replacement in the shared GmlRuntime
    r = w.Handle(RunnerType::VM, Req("revert " + N + " v1 100000\n"), now);
    CHECK(!r.applied && r.code == "revert" && fake.active.count(100000));
    r = w.Handle(RunnerType::VM, Req("revert " + N + " v2 1\n"), now);
    CHECK(r.applied && w.Active() == 0 && fake.reverted == std::vector<int>{1});
    r = w.Handle(RunnerType::VM, Req("revert " + N + " v3 1\n"), now);
    CHECK(!r.applied && fake.reverted.size() == 1);

    // Release reverts everything, newest first.
    r = w.Handle(RunnerType::VM, Req("apply " + N + " b1 =t1 =x\n"), now);
    const int first = r.id;
    r = w.Handle(RunnerType::VM, Req("apply " + N + " b2 =t1 =y\n"), now);
    const int second = r.id;
    r = w.Handle(RunnerType::VM, Req("release " + N + " b3\n"), now);
    CHECK(r.applied && w.Active() == 0 && fake.reverted == (std::vector<int>{1, second, first}));

    // Lease: no heartbeat for five seconds reverts; heartbeats keep it; a stalled game thread
    // (no callbacks) does not count against the editor.
    r = w.Handle(RunnerType::VM, Req("apply " + N + " c1 =t =x\n"), now);
    for (int i = 0; i < 8; ++i) { now += 1000; w.ExpireLease(now); w.Handle(RunnerType::VM, Req("heartbeat " + N + " h" + std::to_string(i) + "\n"), now); }
    CHECK(w.Active() == 1);
    now += 4000; w.ExpireLease(now); // one 4 s callback gap: the game itself was not running
    CHECK(w.Active() == 1);
    for (int i = 0; i < 4; ++i) { now += 1000; w.ExpireLease(now); }
    CHECK(w.Active() == 1);
    now += 1000; w.ExpireLease(now);
    CHECK(w.Active() == 0 && fake.active.size() == 1); // only the other plugin's entry is left

    // Unavailable compiler: apply is refused, but undo paths still work.
    r = w.Handle(RunnerType::VM, Req("apply " + N + " d1 =t =x\n"), now);
    fake.ready = false; fake.readyError = "has no ExecuteCodeObject";
    r = w.Handle(RunnerType::VM, Req("session\n"), now);
    CHECK(!r.liveCode && r.error == "has no ExecuteCodeObject");
    r = w.Handle(RunnerType::VM, Req("apply " + N + " d2 =t =x\n"), now);
    CHECK(!r.applied && r.code == "unavailable");
    r = w.Handle(RunnerType::VM, Req("revert " + N + " d3 " + std::to_string(fake.next) + "\n"), now);
    CHECK(r.applied && w.Active() == 0);
    fake.ready = true;

    // Replacement limit: refuse rather than apply something auto-revert would not know about.
    for (size_t i = 0; i < LiveMaxReplacements; ++i)
        CHECK(w.Handle(RunnerType::VM, Req("apply " + N + " e" + std::to_string(i) + " =t =x\n"), now).applied);
    const auto before = fake.applies;
    r = w.Handle(RunnerType::VM, Req("apply " + N + " full =t =x\n"), now);
    CHECK(!r.applied && r.code == "limit" && fake.applies == before);
    w.RevertAll(); CHECK(w.Active() == 0 && fake.active.size() == 1);
    puts("SYNTHETIC live-code tests passed: parser, nonce, dedupe/status, compile errors, bounded replies, owned reverts, release order, lease, unavailable compiler, limit");
    return 0;
}
