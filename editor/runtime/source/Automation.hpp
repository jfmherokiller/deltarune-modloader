#pragma once
// Game automation channel (ROADMAP 69, t_20e08a21): RunnerAuto-<pid> / relay channel `auto`.
// Lets tests drive a running game without OS input or screenshots: state, keys (the runner's own
// keyboard_key_press/release), wait-for conditions, the text drawn last frame, and GML eval.
// Off unless `[editor] automation=1` in mods\modloader.ini or RUNNER_AUTOMATION=1.
//
// This translation unit is data-only (no YYTK): the request grammar, the session/enable rules,
// the key queue, the wait state machine and the draw_text double buffer. Everything that touches
// the runner goes through an AutoBackend (production: AutomationBackend.cpp; tests: a fake). All
// AutomationController calls are made on the game thread: Begin() for a request taken from the
// transport, Tick() once per frame, FrameBoundary() at the end of a frame (IDXGISwapChain::Present).
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
namespace RunnerEditor {
constexpr size_t AutoNonceHex = 32;
constexpr size_t AutoEvalSourceMax = 16384, AutoEvalResultMax = 65536, AutoConditionMax = 512, AutoFilterMax = 256;
// The longest line is an eval: every source byte percent-encoded (3 bytes) plus the fixed fields.
constexpr size_t AutoMaxRequest = 3 * AutoEvalSourceMax + 512;
constexpr size_t AutoMaxResponse = 1u << 20; // a text reply stops adding items before this (`more`)
constexpr size_t AutoKeyQueueMax = 256;      // queued key actions (a tap is two: down, up)
constexpr uint32_t AutoHoldMax = 600;        // frames per hold / idle step
constexpr uint64_t AutoWaitMaxMs = 120000;
constexpr uint64_t AutoJobMilliseconds = 6000; // non-wait requests: an eval's first compile is slow
constexpr uint64_t AutoWaitSlackMs = 3000;     // the transport waits this much past a wait's timeout
constexpr size_t TextFrameItemsMax = 2000, TextFrameBytesMax = 256 * 1024, TextItemBytesMax = 512;
constexpr size_t AutoKeyLogMax = 16;           // per-press keyboard_check_pressed observations kept for `state`

enum class AutoOp { Session, Enable, State, Keys, Wait, Text, Eval };
enum AutoCapability : uint8_t { AutoCapInput = 1, AutoCapEval = 2 };

struct KeyAction {
    enum Kind : uint8_t { Down, Up, Idle } kind = Idle;
    uint8_t vk = 0;
    uint32_t after = 0; // frames until the next action may run (0 = same frame)
};
struct AutoLiteral {
    enum Kind : uint8_t { Number, String, Undefined } kind = Number;
    double number = 0; std::string text;
};
struct AutoCondition {
    enum Kind : uint8_t { Room, InstanceExists, Global, TextContains, Frames } kind = Frames;
    enum Cmp : uint8_t { Eq, Ne, Lt, Le, Gt, Ge } cmp = Eq;
    bool negate = false;   // !instance_exists(...)
    std::string name;      // room, object, global variable, or the text to find
    int32_t index = -1;    // global.<name>[index]; -1 = not indexed
    AutoLiteral literal;
    uint64_t frames = 0;
};
struct AutoRequest {
    AutoOp op = AutoOp::Session;
    std::string nonce, requestId;
    uint8_t caps = 0;                    // enable
    std::vector<KeyAction> keys;         // keys
    uint64_t timeoutMs = 0; bool anyRoom = false; AutoCondition condition; // wait
    std::string filter;                  // text (empty = everything)
    bool expression = true; bool global = true; int32_t self = 0; std::string source; // eval
};
// One newline-terminated line; false = malformed (the transport disconnects without a reply).
bool ParseAutoRequest(std::string_view line, AutoRequest& out);
// The condition grammar on its own (the `wait` field after percent-decoding).
bool ParseAutoCondition(std::string_view text, AutoCondition& out);
// A key name: one letter or digit, a GameMaker vk_ name with or without the prefix, or #<1..255>.
bool ParseAutoKey(std::string_view name, uint8_t& vk);
// The transport's own reply when the game thread never answered (`expired`) or answered too late.
std::string EncodeAutoTransport(const AutoRequest& request, uint32_t pid, const char* code, const char* error);

// draw_text* capture, double-buffered: the hooks append to the current frame; FrameBoundary makes
// it the readable last frame. Game thread only, so no locking.
struct TextItem { std::string text; double x = 0, y = 0; int32_t font = -1; uint32_t order = 0; uint8_t fn = 0; };
struct TextFrame {
    std::vector<TextItem> items;
    uint64_t frame = 0; size_t bytes = 0; uint32_t dropped = 0; uint32_t calls = 0; bool complete = false;
};
const char* TextFunctionName(uint8_t fn); // index into the hooked draw_text* family
constexpr uint8_t TextFunctionCount = 8;
class TextCapture {
public:
    void Add(uint8_t fn, std::string_view text, double x, double y);
    void SetFont(int32_t font) { font_ = font; }
    void EndFrame(uint64_t frame);
    const TextFrame& Last() const { return frames_[cur_ ^ 1]; }
    const TextFrame& Current() const { return frames_[cur_]; }
    // `needle` in one item, or in all items of the last frame joined in draw order (writers that
    // draw one character per call). 0 = no, 1 = in an item, 2 = only in the joined text.
    int Contains(std::string_view needle) const;
private:
    TextFrame frames_[2];
    int cur_ = 0;
    int32_t font_ = -1;
};

// A runner value reduced to what the protocol compares and prints.
struct AutoValue {
    enum Kind : uint8_t { Number, String, Undefined, Other } kind = Undefined;
    double number = 0; std::string text, type = "undefined"; bool truncated = false;
};
// What the controller needs from the runner. Game thread only.
struct AutoBackend {
    virtual ~AutoBackend() = default;
    virtual std::string NewNonce() = 0;                       // 32 lowercase hex characters
    virtual bool Room(std::string& name, int32_t& index) = 0;
    virtual double Fps() = 0;                                 // <0 = unknown
    virtual std::string DataDir() = 0;                        // DataDirFromCommandLine; "" = unknown
    virtual const char* RunnerType() = 0;                     // "vm", "yyc" or "unknown"
    virtual bool InstanceExists(const std::string& object, bool& exists, std::string& err) = 0;
    virtual bool GlobalValue(const std::string& name, int32_t index, AutoValue& out, std::string& err) = 0;
    virtual bool Key(uint8_t vk, bool down) = 0;              // keyboard_key_press / keyboard_key_release
    virtual bool KeyState(uint8_t vk, bool& pressed, bool& held) = 0; // keyboard_check_pressed / keyboard_check
    virtual bool EvalAvailable(std::string& why) = 0;
    // false with `err` (compile or runtime error); an err starting "exception" means the VM was
    // left mid-run and eval is disabled for the process.
    virtual bool Eval(const std::string& source, bool global, int32_t self, AutoValue& out, std::string& err) = 0;
    virtual std::string FontName(int32_t font) = 0;
    virtual uint32_t TextHooks() = 0;                         // draw_text* routines hooked
};

class AutomationController {
public:
    explicit AutomationController(AutoBackend& backend) : backend_(backend) {}
    // A request taken from the transport. True = answered now (`reply`); false = a wait that stays
    // pending until Tick (or End) answers it.
    bool Begin(const AutoRequest& request, uint64_t now, std::string& reply);
    // Once per frame: run due key actions, check the pending wait. True = the wait finished.
    bool Tick(uint64_t now, std::string& reply);
    // Present: the text frame drawn so far becomes the readable one; the frame counter advances.
    void FrameBoundary();
    // The pending wait's client went away: forget it.
    void Abandon() { waiting_ = false; }
    // game_end / game_change / game_restart / unload: true = a pending wait was answered.
    bool End(const char* reason, std::string& reply);
    bool Waiting() const { return waiting_; }
    uint64_t Frame() const { return frame_; }
    TextCapture& Text() { return text_; }
    void SetFrameSource(const char* source) { frameSource_ = source; }
    size_t QueuedKeys() const { return queue_.size(); }
private:
    struct KeyLog { uint8_t vk = 0; uint64_t frame = 0; uint32_t pressedFrames = 0, heldFrames = 0, checks = 0; };
    std::string Head(const AutoRequest& q, bool ok, const char* code, const std::string& error) const;
    std::string Fail(const AutoRequest& q, const char* code, const std::string& error) const;
    std::string State(const AutoRequest& q);
    std::string TextReply(const AutoRequest& q);
    std::string EvalReply(const AutoRequest& q);
    // 1 = met, 0 = not met, -1 = cannot be evaluated (error in `err`)
    int Check(std::string& err);
    std::string WaitReply(const char* outcome, uint64_t now, const std::string& error);
    void RunKeys();
    void ReleaseHeld();
    AutoBackend& backend_;
    TextCapture text_;
    std::string nonce_;
    uint8_t enabled_ = 0;
    bool evalBroken_ = false;
    std::string evalBrokenReason_;
    uint64_t frame_ = 0, nextKeyFrame_ = 0;
    std::vector<KeyAction> queue_; // front = next action
    std::array<bool, 256> held_{};
    std::array<KeyLog, AutoKeyLogMax> keyLog_{}; size_t keyLogNext_ = 0, keyLogCount_ = 0;
    const char* frameSource_ = "none";
    // the pending wait
    bool waiting_ = false;
    AutoRequest wait_;
    uint64_t waitStart_ = 0, waitStartFrame_ = 0;
    int32_t waitRoom_ = -1;
    std::string lastRoom_, lastValue_;
};
}
