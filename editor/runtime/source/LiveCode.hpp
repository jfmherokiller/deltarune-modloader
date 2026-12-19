#pragma once
// Tier E live GML replacement.  The wire format deliberately has no eval command: a request
// names one existing script/code entry and supplies its replacement body.  All runner access is
// made by LiveCodeWriter on the established game thread.
#include "RuntimeBridge.hpp"
#include <array>
#include <string>
#include <string_view>
namespace YYTK { struct YYTKInterface; }
namespace RunnerEditor {
constexpr size_t LiveMaxRequest = 2048, LiveMaxResponse = 4096, LiveNonceHex = 32, LiveSourceMax = 512;
constexpr uint64_t LiveLeaseMilliseconds = 5000;
enum class LiveOp { Session, Apply, Revert, Release, Heartbeat, Status };
struct LiveRequest { LiveOp op = LiveOp::Session; std::string nonce, requestId, target, source; int id = 0; };
struct LiveResponse {
    LiveOp op = LiveOp::Session; uint32_t pid = 0; std::string nonce, requestId, error, code, runnerType = "unknown";
    bool liveCode = false, applied = false, unknown = false, duplicate = false; int id = 0; uint64_t sampledAt = 0;
};
bool ParseLiveRequest(std::string_view line, LiveRequest& out);
std::string EncodeLiveResponse(const LiveResponse& value);
class LiveCodeWriter {
public:
    explicit LiveCodeWriter(const std::string& nonce) : nonce_(nonce) {}
    LiveResponse Handle(YYTK::YYTKInterface* yytk, RunnerType runner, const LiveRequest& request);
    void RevertAll(); // game thread, used on module unload and an explicit editor disconnect
    void ExpireLease(uint64_t now); // game thread: a lost editor heartbeat restores original code
private:
    const LiveResponse* Find(const std::string& id) const;
    void Remember(const LiveResponse& response);
    std::string nonce_;
    std::array<LiveResponse, 64> recent_{}; size_t next_ = 0;
    std::array<int, 128> replacements_{}; size_t replacementCount_ = 0;
    uint64_t leaseHeartbeat_ = 0;
};
}
