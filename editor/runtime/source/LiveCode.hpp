#pragma once
// Tier E live GML replacement (ROADMAP 16).  The wire format deliberately has no eval command: a
// request names one existing script/code entry and supplies its replacement body.  All runner
// access is made by LiveCodeWriter on the established game thread, through a LiveBackend
// (production: the shared GmlRuntime, LiveBackend.cpp; tests: a fake).
#include "RuntimeBridge.hpp"
#include <array>
#include <string>
#include <string_view>
namespace RunnerEditor {
// A body of up to 64 KiB, percent-encoded (at most 3 bytes per byte), plus the fixed fields.
constexpr size_t LiveSourceMax = 65536, LiveMaxRequest = 3 * LiveSourceMax + 512, LiveMaxResponse = 4096, LiveNonceHex = 32;
constexpr size_t LiveErrorMax = 3000; // longer compiler output is cut so the reply always fits
constexpr uint64_t LiveLeaseMilliseconds = 5000;
// The game thread compiles synchronously; a first compile can take a few hundred ms.
constexpr uint64_t LiveJobMilliseconds = 6000;
constexpr size_t LiveMaxReplacements = 128;
enum class LiveOp { Session, Apply, Revert, Release, Heartbeat, Status };
struct LiveRequest { LiveOp op = LiveOp::Session; std::string nonce, requestId, target, source; int id = 0; };
struct LiveResponse {
    LiveOp op = LiveOp::Session; uint32_t pid = 0; std::string nonce, requestId, error, code, runnerType = "unknown";
    bool liveCode = false, applied = false, unknown = false, duplicate = false; int id = 0; uint64_t sampledAt = 0;
};
bool ParseLiveRequest(std::string_view line, LiveRequest& out);
std::string EncodeLiveResponse(const LiveResponse& value);
// What the writer needs from the runtime. All calls are made on the game thread.
struct LiveBackend {
    virtual ~LiveBackend() = default;
    virtual bool Ready(std::string& err) = 0;   // compiler ready and this runner can link code
    virtual int Apply(const std::string& target, const std::string& source, std::string& err) = 0; // id > 0
    virtual bool Revert(int id, std::string& err) = 0;
};
LiveBackend& GmlRuntimeLiveBackend(); // LiveBackend.cpp: gmlrt::ApplyLive / RevertLive
class LiveCodeWriter {
public:
    LiveCodeWriter(const std::string& nonce, LiveBackend& backend) : nonce_(nonce), backend_(backend) {}
    LiveResponse Handle(RunnerType runner, const LiveRequest& request, uint64_t now);
    void RevertAll(); // game thread, used on module unload and an explicit editor disconnect
    // Game thread, every callback: a lost editor heartbeat restores the original code. Time in
    // which the game thread itself did not run (a load hitch, a breakpoint) does not count.
    void ExpireLease(uint64_t now);
    size_t Active() const { return replacementCount_; }
private:
    const LiveResponse* Find(const std::string& id) const;
    void Remember(const LiveResponse& response);
    bool Owns(int id) const;
    void Forget(int id);
    std::string nonce_;
    LiveBackend& backend_;
    std::array<LiveResponse, 64> recent_{}; size_t next_ = 0;
    std::array<int, LiveMaxReplacements> replacements_{}; size_t replacementCount_ = 0;
    uint64_t leaseHeartbeat_ = 0, lastTick_ = 0;
};
}
