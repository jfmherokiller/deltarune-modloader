// SYNTHETIC automation protocol/controller tests. No game source, decoded GML or runner access.
#include "../source/Automation.hpp"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>
using namespace RunnerEditor;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
static const std::string N(32, 'a');
static AutoRequest Req(const std::string& line) { AutoRequest q; if (!ParseAutoRequest(line, q)) { fprintf(stderr, "invalid fixture request: %s", line.c_str()); std::abort(); } return q; }
struct Fake final : AutoBackend {
    std::string room = "launcher", data = "chapter5_windows"; int roomIndex = 1; double fps = 60;
    bool exists = false, eval = true; std::map<std::string, AutoValue> globals;
    std::vector<std::pair<uint8_t,bool>> keys; std::map<uint8_t, int> pressChecks;
    std::string NewNonce() override { return N; }
    bool Room(std::string& out, int32_t& index) override { out = room; index = roomIndex; return true; }
    double Fps() override { return fps; } std::string DataDir() override { return data; } const char* RunnerType() override { return "vm"; }
    bool InstanceExists(const std::string&, bool& out, std::string&) override { out = exists; return true; }
    bool GlobalValue(const std::string& name, int32_t, AutoValue& out, std::string& err) override { auto i=globals.find(name); if(i==globals.end()){ err="global missing"; return false;} out=i->second; return true; }
    bool Key(uint8_t vk, bool down) override { keys.emplace_back(vk, down); return true; }
    bool KeyState(uint8_t vk, bool& pressed, bool& held) override { auto& n=pressChecks[vk]; pressed = n++ == 0; held = n < 4; return true; }
    bool EvalAvailable(std::string& why) override { if(!eval) why="fake compiler unavailable"; return eval; }
    bool Eval(const std::string& source, bool, int32_t, AutoValue& out, std::string& err) override { if(source.find("bad") != std::string::npos){err="compile error";return false;} out.kind=AutoValue::Number;out.number=5;out.text="5";out.type="real";return true; }
    std::string FontName(int32_t font) override { return font == 3 ? "fnt_test" : ""; } uint32_t TextHooks() override { return 8; }
};
int main() {
    AutoRequest q;
    // Strict line grammar, percent decoding, limits and condition forms.
    CHECK(ParseAutoRequest("session\n", q) && q.op == AutoOp::Session);
    CHECK(ParseAutoRequest("enable "+N+" one input,eval\n", q) && q.caps == (AutoCapInput|AutoCapEval));
    CHECK(ParseAutoRequest("keys "+N+" two z:2 left+ left- _:3\n", q) && q.keys.size() == 5 && q.keys[0].vk == 'Z');
    CHECK(ParseAutoRequest("wait "+N+" three 120000 room =global.chapter%20%3E%3D%205\n", q) && q.condition.kind == AutoCondition::Global && q.condition.name == "chapter");
    CHECK(ParseAutoRequest("wait "+N+" four 5 any =text%20contains%20%22PLAY%22\n", q) && q.condition.kind == AutoCondition::TextContains);
    CHECK(ParseAutoRequest("eval "+N+" five expr global =global.chapter\n", q) && q.source == "global.chapter");
    for (const std::string& bad : std::vector<std::string>{"state\n", "keys "+N+" x z:0\n", "wait "+N+" x 120001 room =frames%20%3E%3D%201\n", "eval "+N+" x expr global =%00\n", "text "+N+" x =\n", "enable "+N+" x input,other\n"}) CHECK(!ParseAutoRequest(bad, q));
    AutoCondition c; CHECK(ParseAutoCondition("instance_exists(obj_player)", c) && c.kind == AutoCondition::InstanceExists);
    CHECK(ParseAutoCondition("!instance_exists(obj_player)", c) && c.negate);
    CHECK(ParseAutoCondition("global.message == \"hi \\\"there\\\"\"", c) && c.literal.text == "hi \"there\"");
    CHECK(!ParseAutoCondition("global.x = nope", c));

    Fake fake; fake.globals["chapter"] = {AutoValue::Number, 4, "4", "real"};
    AutomationController a(fake); std::string reply;
    CHECK(a.Begin(Req("session\n"), 0, reply) && reply.find("\"nonce\":\""+N) != std::string::npos);
    CHECK(a.Begin(Req("state "+std::string(32,'b')+" s\n"), 0, reply) && reply.find("\"code\":\"session\"") != std::string::npos);
    CHECK(a.Begin(Req("enable "+N+" e input,eval\n"), 0, reply) && reply.find("input") != std::string::npos);
    // First key action runs now; after two frame boundaries key-up happens and a fresh press logs once.
    const std::pair<uint8_t, bool> firstKey{'Z', true};
    CHECK(a.Begin(Req("keys "+N+" k z:2\n"), 1, reply) && fake.keys.size() == 1 && fake.keys[0] == firstKey);
    a.FrameBoundary(); a.Tick(2, reply); a.FrameBoundary(); a.Tick(3, reply);
    CHECK(fake.keys.size() == 2 && !fake.keys[1].second);
    CHECK(a.Begin(Req("state "+N+" state\n"), 4, reply) && reply.find("\"pressedFrames\":1") != std::string::npos);
    // Wait stays pending then completes after one global observation changes.
    CHECK(!a.Begin(Req("wait "+N+" wait 20 room =global.chapter%20%3E%3D%205\n"), 10, reply) && a.Waiting());
    fake.globals["chapter"].number = 5; fake.globals["chapter"].text = "5";
    CHECK(a.Tick(12, reply) && reply.find("\"outcome\":\"met\"") != std::string::npos && !a.Waiting());
    // A timed-out wait includes the latest observation; expiry and room change have explicit outcomes.
    CHECK(!a.Begin(Req("wait "+N+" timeout 3 any =frames%20%3E%3D%209999\n"), 20, reply));
    CHECK(a.Tick(23, reply) && reply.find("\"outcome\":\"timeout\"") != std::string::npos);
    CHECK(!a.Begin(Req("wait "+N+" waitroom 20 room =instance_exists%28obj_player%29\n"), 30, reply));
    fake.room = "chapter"; fake.roomIndex = 2;
    CHECK(a.Tick(31, reply) && reply.find("\"outcome\":\"roomChanged\"") != std::string::npos);
    // Double buffer: current calls are not visible until FrameBoundary; limits report dropped items.
    a.Text().SetFont(3); a.Text().Add(0, "PLA", 1, 2); a.Text().Add(1, "Y", 3, 4);
    CHECK(a.Text().Contains("PLAY") == 0); a.FrameBoundary();
    CHECK(a.Text().Contains("PLAY") == 2);
    CHECK(a.Begin(Req("text "+N+" text\n"), 40, reply) && reply.find("fnt_test") != std::string::npos);
    CHECK(a.Text().Contains("PLAY") == 2);
    for (size_t i=0; i<TextFrameItemsMax+2; ++i) a.Text().Add(0, "x", 0, 0);
    a.FrameBoundary(); CHECK(a.Begin(Req("text "+N+" bound\n"), 41, reply) && reply.find("\"bounded\":true") != std::string::npos);
    CHECK(a.Begin(Req("eval "+N+" ev expr global =global.chapter\n"), 42, reply) && reply.find("\"value\":5") != std::string::npos);
    CHECK(a.Begin(Req("eval "+N+" bad expr global =bad\n"), 42, reply) && reply.find("\"code\":\"eval\"") != std::string::npos);
    puts("SYNTHETIC automation tests passed: grammar, session/enable, key queue, wait outcomes, text double-buffer/bounds, eval");
    return 0;
}
