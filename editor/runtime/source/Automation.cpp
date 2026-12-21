#include "Automation.hpp"
#include "InspectorProtocol.hpp"
#include "LiveCode.hpp"
#include <Windows.h>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <map>
namespace RunnerEditor {
namespace {
const char* OpName(AutoOp o) {
    switch (o) {
    case AutoOp::Session: return "session"; case AutoOp::Enable: return "enable"; case AutoOp::State: return "state";
    case AutoOp::Keys: return "keys"; case AutoOp::Wait: return "wait"; case AutoOp::Text: return "text"; default: return "eval";
    }
}
bool Ident(std::string_view s) {
    if (s.empty() || s.size() > 128 || !(std::isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
    return std::all_of(s.begin(), s.end(), [](char c) { return std::isalnum((unsigned char)c) || c == '_'; });
}
template <class T> bool Number(std::string_view s, T& out) {
    if (s.empty()) return false;
    auto r = std::from_chars(s.data(), s.data() + s.size(), out);
    return r.ec == std::errc{} && r.ptr == s.data() + s.size();
}
std::string Num(double v) {
    if (!std::isfinite(v)) return "null";
    char text[64]; auto r = std::to_chars(text, text + sizeof(text), v);
    return std::string(text, r.ptr);
}
std::string Str(std::string_view s, size_t max = 4096) { return InspectJsonString(s, max); }
std::string Bool(bool b) { return b ? "true" : "false"; }
void SkipSpace(std::string_view& s) { while (!s.empty() && s.front() == ' ') s.remove_prefix(1); }
bool Eat(std::string_view& s, std::string_view word) { if (s.substr(0, word.size()) != word) return false; s.remove_prefix(word.size()); return true; }
std::string_view IdentPrefix(std::string_view& s) {
    size_t n = 0;
    while (n < s.size() && (std::isalnum((unsigned char)s[n]) || s[n] == '_')) ++n;
    auto r = s.substr(0, n); s.remove_prefix(n); return r;
}
// "..." with \" and \\ escapes; the whole remainder after it must be blank.
bool Quoted(std::string_view& s, std::string& out) {
    if (s.empty() || s.front() != '"') return false;
    out.clear();
    for (size_t i = 1; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size() && (s[i + 1] == '"' || s[i + 1] == '\\')) { out += s[++i]; continue; }
        if (s[i] == '"') { s.remove_prefix(i + 1); return true; }
        out += s[i];
    }
    return false;
}
bool Cmp(std::string_view& s, AutoCondition::Cmp& c) {
    if (Eat(s, "==")) c = AutoCondition::Eq; else if (Eat(s, "!=")) c = AutoCondition::Ne;
    else if (Eat(s, "<=")) c = AutoCondition::Le; else if (Eat(s, ">=")) c = AutoCondition::Ge;
    else if (Eat(s, "<")) c = AutoCondition::Lt; else if (Eat(s, ">")) c = AutoCondition::Gt;
    else return false;
    return true;
}
struct KeyName { const char* name; uint8_t vk; };
// GameMaker's vk_* constants (the runner's own key codes; letters and digits are their ASCII codes).
constexpr KeyName Keys[] = {
    {"left", 37}, {"right", 39}, {"up", 38}, {"down", 40}, {"enter", 13}, {"return", 13}, {"escape", 27},
    {"space", 32}, {"shift", 16}, {"control", 17}, {"alt", 18}, {"backspace", 8}, {"tab", 9}, {"home", 36},
    {"end", 35}, {"delete", 46}, {"insert", 45}, {"pageup", 33}, {"pagedown", 34}, {"pause", 19},
    {"printscreen", 44}, {"lshift", 160}, {"rshift", 161}, {"lcontrol", 162}, {"rcontrol", 163}, {"lalt", 164},
    {"ralt", 165}, {"multiply", 106}, {"add", 107}, {"subtract", 109}, {"decimal", 110}, {"divide", 111},
};
}

bool ParseAutoKey(std::string_view name, uint8_t& vk) {
    if (name.empty() || name.size() > 24) return false;
    std::string lower(name);
    for (auto& c : lower) c = static_cast<char>(std::tolower((unsigned char)c));
    if (lower.size() == 1 && std::isalnum((unsigned char)lower[0])) { vk = static_cast<uint8_t>(std::toupper((unsigned char)lower[0])); return true; }
    if (lower[0] == '#') { int n = 0; if (!Number(std::string_view(lower).substr(1), n) || n < 1 || n > 255) return false; vk = static_cast<uint8_t>(n); return true; }
    std::string_view key(lower);
    if (key.substr(0, 3) == "vk_") key.remove_prefix(3);
    for (const auto& k : Keys) if (key == k.name) { vk = k.vk; return true; }
    int n = 0;
    if (key.size() >= 2 && key[0] == 'f' && Number(key.substr(1), n) && n >= 1 && n <= 12) { vk = static_cast<uint8_t>(111 + n); return true; }
    if (key.substr(0, 6) == "numpad" && Number(key.substr(6), n) && n >= 0 && n <= 9) { vk = static_cast<uint8_t>(96 + n); return true; }
    return false;
}

bool ParseAutoCondition(std::string_view s, AutoCondition& out) {
    if (s.empty() || s.size() > AutoConditionMax) return false;
    AutoCondition c;
    SkipSpace(s);
    while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
    if (Eat(s, "room")) {
        SkipSpace(s);
        if (!Cmp(s, c.cmp) || (c.cmp != AutoCondition::Eq && c.cmp != AutoCondition::Ne)) return false;
        SkipSpace(s);
        if (!Ident(s)) return false;
        c.kind = AutoCondition::Room; c.name = s;
    } else if (s.front() == '!' || s.substr(0, 15) == "instance_exists") {
        if (Eat(s, "!")) { c.negate = true; SkipSpace(s); }
        if (!Eat(s, "instance_exists")) return false;
        SkipSpace(s);
        if (!Eat(s, "(")) return false;
        SkipSpace(s);
        auto name = IdentPrefix(s);
        SkipSpace(s);
        if (!Ident(name) || s != ")") return false;
        c.kind = AutoCondition::InstanceExists; c.name = name;
    } else if (Eat(s, "global.")) {
        auto name = IdentPrefix(s);
        if (!Ident(name)) return false;
        c.name = name;
        if (Eat(s, "[")) {
            auto end = s.find(']');
            if (end == std::string_view::npos || !Number(s.substr(0, end), c.index) || c.index < 0) return false;
            s.remove_prefix(end + 1);
        }
        SkipSpace(s);
        if (!Cmp(s, c.cmp)) return false;
        SkipSpace(s);
        if (s.empty()) return false;
        if (s.front() == '"') {
            if (!Quoted(s, c.literal.text) || !s.empty()) return false;
            c.literal.kind = AutoLiteral::String;
        } else if (s == "true" || s == "false") { c.literal.number = s == "true" ? 1 : 0; }
        else if (s == "undefined") {
            if (c.cmp != AutoCondition::Eq && c.cmp != AutoCondition::Ne) return false;
            c.literal.kind = AutoLiteral::Undefined;
        } else if (!Number(s, c.literal.number) || !std::isfinite(c.literal.number)) return false;
        c.kind = AutoCondition::Global;
    } else if (Eat(s, "text")) {
        if (s.empty() || s.front() != ' ') return false;
        SkipSpace(s);
        if (!Eat(s, "contains") || s.empty() || s.front() != ' ') return false;
        SkipSpace(s);
        if (!s.empty() && s.front() == '"') { if (!Quoted(s, c.name) || !s.empty()) return false; }
        else c.name = s;
        if (c.name.empty() || c.name.size() > AutoFilterMax) return false;
        c.kind = AutoCondition::TextContains;
    } else if (Eat(s, "frames")) {
        SkipSpace(s);
        if (!Eat(s, ">=")) return false;
        SkipSpace(s);
        if (!Number(s, c.frames)) return false;
        c.kind = AutoCondition::Frames;
    } else return false;
    out = std::move(c);
    return true;
}

bool ParseAutoRequest(std::string_view line, AutoRequest& out) {
    if (line.empty() || line.size() > AutoMaxRequest || line.back() != '\n' || line.find_first_of("\r\t") != std::string_view::npos) return false;
    line.remove_suffix(1);
    AutoRequest q; std::string_view op;
    if (!LineToken(line, op)) return false;
    if (op == "session") { if (!line.empty()) return false; out = std::move(q); return true; }
    std::string_view nonce, id;
    if (!LineToken(line, nonce) || !LineToken(line, id) || !LineNonce(nonce) || !LineRequestId(id)) return false;
    q.nonce = nonce; q.requestId = id;
    std::string_view t;
    if (op == "state") { if (!line.empty()) return false; q.op = AutoOp::State; }
    else if (op == "enable") {
        if (!LineToken(line, t) || !line.empty()) return false;
        while (!t.empty()) {
            auto comma = t.find(',');
            auto cap = t.substr(0, comma);
            if (cap == "input") q.caps |= AutoCapInput; else if (cap == "eval") q.caps |= AutoCapEval; else return false;
            if (comma == std::string_view::npos) break;
            t.remove_prefix(comma + 1);
            if (t.empty()) return false;
        }
        q.op = AutoOp::Enable;
    } else if (op == "keys") {
        if (line.empty()) return false;
        while (!line.empty()) {
            if (!LineToken(line, t) || t.size() > 32) return false;
            KeyAction a; std::string_view name = t; uint32_t hold = 1;
            const char last = t.back();
            if (last == '+' || last == '-') {
                name = t.substr(0, t.size() - 1);
                if (!ParseAutoKey(name, a.vk)) return false;
                a.kind = last == '+' ? KeyAction::Down : KeyAction::Up;
                q.keys.push_back(a);
            } else {
                const auto colon = t.find(':');
                if (colon != std::string_view::npos) {
                    name = t.substr(0, colon);
                    if (!Number(t.substr(colon + 1), hold) || hold < 1 || hold > AutoHoldMax) return false;
                }
                if (name == "_") {
                    if (colon == std::string_view::npos) return false;
                    a.kind = KeyAction::Idle; a.after = hold; q.keys.push_back(a);
                } else {
                    if (!ParseAutoKey(name, a.vk)) return false;
                    // A tap: down for `hold` frames, then up for one frame so the next press is new.
                    a.kind = KeyAction::Down; a.after = hold; q.keys.push_back(a);
                    a.kind = KeyAction::Up; a.after = 1; q.keys.push_back(a);
                }
            }
            if (q.keys.size() > AutoKeyQueueMax) return false;
        }
        q.op = AutoOp::Keys;
    } else if (op == "wait") {
        std::string_view timeout, scope, cond; std::string text;
        if (!LineToken(line, timeout) || !LineToken(line, scope) || !LineToken(line, cond) || !line.empty()) return false;
        if (!Number(timeout, q.timeoutMs) || q.timeoutMs < 1 || q.timeoutMs > AutoWaitMaxMs) return false;
        if (scope == "any") q.anyRoom = true; else if (scope != "room") return false;
        if (!LineField(cond, text, AutoConditionMax) || !ParseAutoCondition(text, q.condition)) return false;
        q.op = AutoOp::Wait;
    } else if (op == "text") {
        if (!line.empty()) {
            if (!LineToken(line, t) || !line.empty() || !LineField(t, q.filter, AutoFilterMax) || q.filter.empty()) return false;
        }
        q.op = AutoOp::Text;
    } else if (op == "eval") {
        std::string_view mode, self, source;
        if (!LineToken(line, mode) || !LineToken(line, self) || !LineToken(line, source) || !line.empty()) return false;
        if (mode == "expr") q.expression = true; else if (mode == "code") q.expression = false; else return false;
        if (self == "global") q.global = true;
        else { q.global = false; if (!Number(self, q.self) || q.self < 0) return false; }
        if (!LineField(source, q.source, AutoEvalSourceMax) || q.source.empty()) return false;
        q.op = AutoOp::Eval;
    } else return false;
    out = std::move(q);
    return true;
}

static std::string HeadFor(const AutoRequest& q, uint32_t pid, bool ok, const char* code, const std::string& error) {
    return "{\"protocol\":1,\"channel\":\"automation\",\"pid\":" + std::to_string(pid) + ",\"op\":\"" + OpName(q.op) +
        "\",\"request\":" + (q.requestId.empty() ? std::string("null") : Str(q.requestId)) + ",\"ok\":" + Bool(ok) +
        ",\"code\":" + (code ? Str(code) : std::string("null")) + ",\"error\":" + (error.empty() ? std::string("null") : Str(error, LiveErrorMax));
}
std::string EncodeAutoTransport(const AutoRequest& q, uint32_t pid, const char* code, const char* error) {
    std::string json = HeadFor(q, pid, false, code, error ? error : "");
    if (q.op == AutoOp::Wait) json += ",\"outcome\":\"unknown\"";
    return json + "}\n";
}

const char* TextFunctionName(uint8_t fn) {
    static const char* names[TextFunctionCount] = {"draw_text", "draw_text_ext", "draw_text_transformed", "draw_text_colour",
        "draw_text_ext_transformed", "draw_text_ext_colour", "draw_text_transformed_colour", "draw_text_ext_transformed_colour"};
    return fn < TextFunctionCount ? names[fn] : "draw_text";
}
void TextCapture::Add(uint8_t fn, std::string_view text, double x, double y) {
    auto& f = frames_[cur_];
    ++f.calls;
    if (f.items.size() >= TextFrameItemsMax) { ++f.dropped; return; }
    std::string clean = InspectText(text, TextItemBytesMax);
    if (f.bytes + clean.size() > TextFrameBytesMax) { ++f.dropped; return; }
    f.bytes += clean.size();
    f.items.push_back(TextItem{std::move(clean), x, y, font_, static_cast<uint32_t>(f.items.size()), fn});
}
void TextCapture::EndFrame(uint64_t frame) {
    frames_[cur_].frame = frame; frames_[cur_].complete = true;
    cur_ ^= 1;
    auto& next = frames_[cur_];
    next.items.clear(); next.bytes = 0; next.dropped = 0; next.calls = 0; next.complete = false; next.frame = 0;
}
int TextCapture::Contains(std::string_view needle) const {
    const auto& f = Last();
    if (!f.complete || needle.empty()) return 0;
    for (const auto& item : f.items) if (item.text.find(needle) != std::string::npos) return 1;
    std::string joined; joined.reserve(f.bytes);
    for (const auto& item : f.items) joined += item.text;
    return joined.find(needle) != std::string::npos ? 2 : 0;
}

std::string AutomationController::Head(const AutoRequest& q, bool ok, const char* code, const std::string& error) const {
    return HeadFor(q, GetCurrentProcessId(), ok, code, error);
}
std::string AutomationController::Fail(const AutoRequest& q, const char* code, const std::string& error) const {
    std::string json = Head(q, false, code, error);
    if (q.op == AutoOp::Wait) json += ",\"outcome\":\"error\"";
    return json + "}\n";
}
static std::string Caps(uint8_t caps) {
    std::string r = "[";
    if (caps & AutoCapInput) r += "\"input\"";
    if (caps & AutoCapEval) r += std::string(caps & AutoCapInput ? "," : "") + "\"eval\"";
    return r + "]";
}
bool AutomationController::Begin(const AutoRequest& q, uint64_t now, std::string& reply) {
    if (q.op == AutoOp::Session) {
        // A new session replaces the old one: new nonce, nothing enabled, no queued or held keys.
        nonce_ = backend_.NewNonce(); enabled_ = 0;
        queue_.clear(); ReleaseHeld();
        std::string why; const bool eval = !evalBroken_ && backend_.EvalAvailable(why);
        reply = Head(q, true, nullptr, {}) + ",\"nonce\":" + Str(nonce_) + ",\"enabled\":[]" +
            ",\"available\":{\"input\":true,\"eval\":" + Bool(eval) + ",\"text\":" + Bool(backend_.TextHooks() > 0) + "}}\n";
        return true;
    }
    if (nonce_.empty() || !SameSecret(q.nonce, nonce_)) { reply = Fail(q, "session", "Session nonce does not match this process (or a newer session replaced it); start a new session"); return true; }
    switch (q.op) {
    case AutoOp::Enable:
        enabled_ |= q.caps;
        reply = Head(q, true, nullptr, {}) + ",\"enabled\":" + Caps(enabled_) + "}\n";
        return true;
    case AutoOp::State: reply = State(q); return true;
    case AutoOp::Text: reply = TextReply(q); return true;
    case AutoOp::Eval: reply = EvalReply(q); return true;
    case AutoOp::Keys: {
        if (!(enabled_ & AutoCapInput)) { reply = Fail(q, "notEnabled", "Input is not enabled for this session; send `enable <nonce> <id> input` first"); return true; }
        if (queue_.size() + q.keys.size() > AutoKeyQueueMax) { reply = Fail(q, "queueFull", "At most " + std::to_string(AutoKeyQueueMax) + " key actions may be queued; " + std::to_string(queue_.size()) + " are pending"); return true; }
        const size_t first = queue_.size();
        queue_.insert(queue_.end(), q.keys.begin(), q.keys.end());
        // The frame each queued action runs on, from the next due frame.
        uint64_t at = (std::max)(frame_, nextKeyFrame_), start = 0, done = 0;
        for (size_t i = 0; i < queue_.size(); ++i) {
            if (i == first) start = at;
            done = at; at += queue_[i].after;
        }
        RunKeys(); // the first due action runs this frame
        reply = Head(q, true, nullptr, {}) + ",\"queued\":" + std::to_string(q.keys.size()) + ",\"pending\":" + std::to_string(queue_.size()) +
            ",\"frame\":" + std::to_string(frame_) + ",\"startFrame\":" + std::to_string(start) + ",\"doneFrame\":" + std::to_string(done) + "}\n";
        return true;
    }
    case AutoOp::Wait: {
        wait_ = q; waitStart_ = now; waitStartFrame_ = frame_; lastValue_.clear();
        std::string room;
        if (!backend_.Room(room, waitRoom_)) waitRoom_ = -1;
        lastRoom_ = room;
        std::string err;
        const int met = Check(err);
        if (met < 0) { reply = WaitReply("error", now, err); return true; }
        if (met > 0) { reply = WaitReply("met", now, {}); return true; }
        waiting_ = true;
        return false;
    }
    default: reply = Fail(q, "op", "Unknown operation"); return true;
    }
}
void AutomationController::ReleaseHeld() {
    for (size_t vk = 0; vk < held_.size(); ++vk) if (held_[vk]) { backend_.Key(static_cast<uint8_t>(vk), false); held_[vk] = false; }
}
void AutomationController::RunKeys() {
    // keyboard_check_pressed / keyboard_check as seen at this point of each of the 8 frames after a
    // press: `state` reports them so a test can prove a press counted exactly once.
    for (size_t i = 0; i < keyLogCount_; ++i) {
        auto& log = keyLog_[i];
        if (log.frame >= frame_ || frame_ - log.frame > 8) continue;
        bool pressed = false, heldNow = false;
        if (backend_.KeyState(log.vk, pressed, heldNow)) { ++log.checks; log.pressedFrames += pressed; log.heldFrames += heldNow; }
    }
    while (!queue_.empty() && frame_ >= nextKeyFrame_) {
        const KeyAction a = queue_.front();
        queue_.erase(queue_.begin());
        if (a.kind != KeyAction::Idle) {
            backend_.Key(a.vk, a.kind == KeyAction::Down);
            held_[a.vk] = a.kind == KeyAction::Down;
            if (a.kind == KeyAction::Down) {
                KeyLog log; log.vk = a.vk; log.frame = frame_;
                bool pressed = false, heldNow = false;
                if (backend_.KeyState(a.vk, pressed, heldNow)) { log.checks = 1; log.pressedFrames = pressed; log.heldFrames = heldNow; }
                keyLog_[keyLogNext_] = log; keyLogNext_ = (keyLogNext_ + 1) % keyLog_.size();
                keyLogCount_ = (std::min)(keyLogCount_ + 1, keyLog_.size());
            }
        }
        nextKeyFrame_ = frame_ + a.after;
    }
}
static bool Compare(const AutoValue& v, const AutoCondition& c) {
    const bool eq = c.cmp == AutoCondition::Eq, ne = c.cmp == AutoCondition::Ne;
    if (c.literal.kind == AutoLiteral::Undefined) return (v.kind == AutoValue::Undefined) == eq;
    if (c.literal.kind == AutoLiteral::Number) {
        if (v.kind != AutoValue::Number) return ne;
        const double a = v.number, b = c.literal.number;
        switch (c.cmp) { case AutoCondition::Eq: return a == b; case AutoCondition::Ne: return a != b; case AutoCondition::Lt: return a < b;
            case AutoCondition::Le: return a <= b; case AutoCondition::Gt: return a > b; default: return a >= b; }
    }
    if (v.kind != AutoValue::String) return ne;
    const int d = v.text.compare(c.literal.text);
    switch (c.cmp) { case AutoCondition::Eq: return d == 0; case AutoCondition::Ne: return d != 0; case AutoCondition::Lt: return d < 0;
        case AutoCondition::Le: return d <= 0; case AutoCondition::Gt: return d > 0; default: return d >= 0; }
}
int AutomationController::Check(std::string& err) {
    const auto& c = wait_.condition;
    switch (c.kind) {
    case AutoCondition::Room: return (lastRoom_ == c.name) == (c.cmp == AutoCondition::Eq) && !lastRoom_.empty() ? 1 : 0;
    case AutoCondition::InstanceExists: {
        bool exists = false;
        if (!backend_.InstanceExists(c.name, exists, err)) return -1;
        lastValue_ = exists ? "true" : "false";
        return exists != c.negate ? 1 : 0;
    }
    case AutoCondition::Global: {
        AutoValue v;
        if (!backend_.GlobalValue(c.name, c.index, v, err)) return -1;
        lastValue_ = v.kind == AutoValue::String ? "\"" + v.text + "\"" : v.text;
        return Compare(v, c) ? 1 : 0;
    }
    case AutoCondition::TextContains: {
        const auto& f = text_.Last();
        lastValue_ = f.complete ? "frame " + std::to_string(f.frame) + ": " + std::to_string(f.items.size()) + " items" : "no completed frame";
        return text_.Contains(c.name) ? 1 : 0;
    }
    default:
        lastValue_ = std::to_string(frame_);
        return frame_ >= c.frames ? 1 : 0;
    }
}
std::string AutomationController::WaitReply(const char* outcome, uint64_t now, const std::string& error) {
    waiting_ = false;
    const bool met = strcmp(outcome, "met") == 0;
    std::string json = Head(wait_, met, met ? nullptr : outcome, error) + ",\"outcome\":" + Str(outcome) +
        ",\"frame\":" + std::to_string(frame_) + ",\"frames\":" + std::to_string(frame_ - waitStartFrame_) +
        ",\"elapsedMs\":" + std::to_string(now >= waitStart_ ? now - waitStart_ : 0) +
        ",\"observed\":{\"room\":" + (lastRoom_.empty() ? std::string("null") : Str(lastRoom_)) +
        ",\"value\":" + (lastValue_.empty() ? std::string("null") : Str(lastValue_)) + "}}\n";
    return json;
}
bool AutomationController::Tick(uint64_t now, std::string& reply) {
    RunKeys();
    if (!waiting_) return false;
    std::string room; int32_t index = -1;
    if (backend_.Room(room, index)) lastRoom_ = room;
    std::string err;
    const int met = Check(err);
    if (met < 0) { reply = WaitReply("error", now, err); return true; }
    if (met > 0) { reply = WaitReply("met", now, {}); return true; }
    // A room change ends a wait that is not about rooms (scope `room`); `any` keeps waiting.
    if (wait_.condition.kind != AutoCondition::Room && !wait_.anyRoom && waitRoom_ >= 0 && index >= 0 && index != waitRoom_) {
        reply = WaitReply("roomChanged", now, "The room changed before the condition held");
        return true;
    }
    if (now - waitStart_ >= wait_.timeoutMs) { reply = WaitReply("timeout", now, "The condition did not hold within " + std::to_string(wait_.timeoutMs) + " ms"); return true; }
    return false;
}
void AutomationController::FrameBoundary() { text_.EndFrame(frame_); ++frame_; }
bool AutomationController::End(const char* reason, std::string& reply) {
    if (!waiting_) return false;
    reply = WaitReply(reason, GetTickCount64(), std::string("The game is ending (") + reason + ")");
    return true;
}
std::string AutomationController::State(const AutoRequest& q) {
    std::string room; int32_t index = -1;
    const bool hasRoom = backend_.Room(room, index);
    const double fps = backend_.Fps();
    const std::string dataDir = backend_.DataDir();
    std::string why; const bool eval = !evalBroken_ && backend_.EvalAvailable(why);
    if (evalBroken_) why = evalBrokenReason_;
    std::string held = "[", log = "[";
    for (size_t vk = 0; vk < held_.size(); ++vk) if (held_[vk]) { if (held.size() > 1) held += ','; held += std::to_string(vk); }
    for (size_t i = 0; i < keyLogCount_; ++i) {
        const auto& k = keyLog_[(keyLogNext_ + keyLog_.size() - keyLogCount_ + i) % keyLog_.size()];
        if (i) log += ',';
        log += "{\"key\":" + std::to_string(k.vk) + ",\"frame\":" + std::to_string(k.frame) + ",\"checks\":" + std::to_string(k.checks) +
            ",\"pressedFrames\":" + std::to_string(k.pressedFrames) + ",\"heldFrames\":" + std::to_string(k.heldFrames) + "}";
    }
    const auto& t = text_.Last();
    return Head(q, true, nullptr, {}) + ",\"frame\":" + std::to_string(frame_) + ",\"fps\":" + (fps < 0 ? std::string("null") : Num(fps)) +
        ",\"room\":" + (hasRoom ? Str(room) : std::string("null")) + ",\"roomIndex\":" + std::to_string(hasRoom ? index : -1) +
        ",\"dataDir\":" + (dataDir.empty() ? std::string("null") : Str(dataDir)) + ",\"runnerType\":" + Str(backend_.RunnerType()) +
        ",\"frameSource\":" + Str(frameSource_) + ",\"enabled\":" + Caps(enabled_) +
        ",\"available\":{\"input\":true,\"eval\":" + Bool(eval) + ",\"text\":" + Bool(backend_.TextHooks() > 0) + "}" +
        ",\"evalUnavailable\":" + (eval || why.empty() ? std::string("null") : Str(why)) +
        ",\"keys\":{\"pending\":" + std::to_string(queue_.size()) + ",\"held\":" + held + "],\"log\":" + log + "]}" +
        ",\"text\":{\"hooks\":" + std::to_string(backend_.TextHooks()) + ",\"frame\":" + (t.complete ? std::to_string(t.frame) : std::string("null")) +
        ",\"items\":" + std::to_string(t.items.size()) + ",\"calls\":" + std::to_string(t.calls) + ",\"dropped\":" + std::to_string(t.dropped) + "}}\n";
}
std::string AutomationController::TextReply(const AutoRequest& q) {
    const auto& f = text_.Last();
    if (backend_.TextHooks() == 0) return Fail(q, "unavailable", "No draw_text* routine could be hooked in this runner");
    std::string items = "[";
    std::map<int32_t, std::string> fonts;
    size_t matched = 0; bool more = false;
    const size_t budget = AutoMaxResponse - 8192;
    for (const auto& item : f.items) {
        if (!q.filter.empty() && item.text.find(q.filter) == std::string::npos) continue;
        ++matched;
        if (more) continue;
        auto font = fonts.find(item.font);
        if (font == fonts.end()) font = fonts.emplace(item.font, item.font < 0 ? std::string() : backend_.FontName(item.font)).first;
        std::string one = "{\"text\":" + Str(item.text, TextItemBytesMax) + ",\"x\":" + Num(item.x) + ",\"y\":" + Num(item.y) +
            ",\"font\":" + std::to_string(item.font) + ",\"fontName\":" + (font->second.empty() ? std::string("null") : Str(font->second)) +
            ",\"order\":" + std::to_string(item.order) + ",\"fn\":" + Str(TextFunctionName(item.fn)) + "}";
        if (items.size() + one.size() > budget) { more = true; continue; }
        if (items.size() > 1) items += ',';
        items += one;
    }
    const int joined = q.filter.empty() ? 0 : text_.Contains(q.filter);
    return Head(q, true, nullptr, {}) + ",\"frame\":" + (f.complete ? std::to_string(f.frame) : std::string("null")) +
        ",\"total\":" + std::to_string(f.items.size()) + ",\"calls\":" + std::to_string(f.calls) + ",\"matched\":" + std::to_string(matched) +
        ",\"dropped\":" + std::to_string(f.dropped) + ",\"bounded\":" + Bool(f.dropped > 0) + ",\"more\":" + Bool(more) +
        ",\"joinedMatch\":" + Bool(joined == 2) + ",\"items\":" + items + "]}\n";
}
std::string AutomationController::EvalReply(const AutoRequest& q) {
    if (!(enabled_ & AutoCapEval)) return Fail(q, "notEnabled", "Eval is not enabled for this session; send `enable <nonce> <id> eval` first");
    if (evalBroken_) return Fail(q, "disabled", evalBrokenReason_);
    std::string why;
    if (!backend_.EvalAvailable(why)) return Fail(q, "unavailable", why.empty() ? "Runtime GML is unavailable in this game" : why);
    const std::string source = q.expression ? "return (" + q.source + "\n);" : q.source;
    AutoValue v; std::string err;
    if (!backend_.Eval(source, q.global, q.self, v, err)) {
        if (err.rfind("exception", 0) == 0) {
            evalBroken_ = true;
            evalBrokenReason_ = "Eval is disabled for this process: an earlier snippet faulted and the VM was not unwound (" + err.substr(0, 200) + ")";
        }
        return Fail(q, "eval", err.empty() ? "Eval failed" : err);
    }
    return Head(q, true, nullptr, {}) + ",\"frame\":" + std::to_string(frame_) + ",\"type\":" + Str(v.type) +
        ",\"value\":" + (v.kind == AutoValue::Number ? Num(v.number) : Str(v.text, AutoEvalResultMax)) +
        ",\"display\":" + Str(v.text, AutoEvalResultMax) + ",\"truncated\":" + Bool(v.truncated) + "}\n";
}
}
