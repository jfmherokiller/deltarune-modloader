#pragma once
// Tier E live GML replacement (ROADMAP 16).  The wire format deliberately has no eval command: a
// request names one existing script/code entry and supplies its replacement body.  All runner
// access is made by LiveCodeWriter on the established game thread, through a LiveBackend
// (production: the shared GmlRuntime, LiveBackend.cpp; tests: a fake).
// `decompile` (ROADMAP 68) is read-only: it returns the GML the VM runs now for one named script or
// code entry (gmlrt::DecompileLive), labelled generated. It never changes code and is never
// remembered for status/dedupe (the reply can be large and repeating it is harmless).
#include "RuntimeBridge.hpp"
#include <array>
#include <string>
#include <string_view>
namespace RunnerEditor {
// A body of up to 64 KiB, percent-encoded (at most 3 bytes per byte), plus the fixed fields.
// Decompiled GML is returned up to LiveDecompileMax bytes (larger than an Apply body, so a big
// script can still be read); the JSON escaping at most doubles it.
constexpr size_t LiveSourceMax = 65536, LiveMaxRequest = 3 * LiveSourceMax + 512, LiveNonceHex = 32;
constexpr size_t LiveDecompileMax = 4 * LiveSourceMax, LiveMaxResponse = 2 * LiveDecompileMax + 4096;
constexpr size_t LiveErrorMax = 3000; // longer compiler output is cut so the reply always fits
constexpr uint64_t LiveLeaseMilliseconds = 5000;
// The game thread compiles synchronously; a first compile can take a few hundred ms.
constexpr uint64_t LiveJobMilliseconds = 6000;
constexpr size_t LiveMaxReplacements = 128;
enum class LiveOp { Session, Apply, Revert, Release, Heartbeat, Status, Decompile };
struct LiveRequest { LiveOp op = LiveOp::Session; std::string nonce, requestId, target, source; int id = 0; };
struct LiveResponse {
    LiveOp op = LiveOp::Session; uint32_t pid = 0; std::string nonce, requestId, error, code, runnerType = "unknown";
    bool liveCode = false, applied = false, unknown = false, duplicate = false; int id = 0; uint64_t sampledAt = 0;
    // decompile: the generated GML, the code entry it came from, the copied bytecode's length and
    // xxh64, whether it is a live script replacement's body, and whether `id` (the live
    // replacement it shows, 0 = none) was applied by this editor session. dataDir: the folder of the
    // data.win this process runs, relative to the game folder ("." = the game folder, empty =
    // unknown); a loose mod mirrors it (mods\<Mod>\<dataDir>\code), so Save to mod can default to it.
    std::string source, entry, dataDir; uint32_t bytes = 0; uint64_t digest = 0; bool body = false, owned = false;
};
struct LiveDecompiled { std::string source, entry, dataDir; uint32_t bytes = 0; uint64_t digest = 0; int liveId = 0; bool body = false; };
bool ParseLiveRequest(std::string_view line, LiveRequest& out);
// Line grammar shared by the live and automation channels: a 32-hex nonce, a request id of at most
// 64 [A-Za-z0-9-], the next space-separated token, an `=`-prefixed percent-encoded field (no NUL,
// at most `max` decoded bytes) and a constant-time secret comparison.
bool LineNonce(std::string_view s);
bool LineRequestId(std::string_view s);
bool LineToken(std::string_view& line, std::string_view& out);
bool LineField(std::string_view token, std::string& out, size_t max);
bool SameSecret(std::string_view a, std::string_view b);
// The decompile reply's dataDir from the process command line (`-game <path to data.win>`, quoted or
// not, relative to the game folder or absolute) and the game folder: "." without -game, a
// '/'-separated relative folder inside the game folder, or "" when it is outside or not plain ASCII.
std::string DataDirFromCommandLine(std::wstring_view commandLine, std::wstring_view gameDir);
std::string EncodeLiveResponse(const LiveResponse& value);
// What the writer needs from the runtime. All calls are made on the game thread.
struct LiveBackend {
    virtual ~LiveBackend() = default;
    virtual bool Ready(std::string& err) = 0;   // compiler ready and this runner can link code
    virtual int Apply(const std::string& target, const std::string& source, std::string& err) = 0; // id > 0
    virtual bool Revert(int id, std::string& err) = 0;
    virtual bool Decompile(const std::string& target, LiveDecompiled& out, std::string& err) = 0; // VM only
};
LiveBackend& GmlRuntimeLiveBackend(); // LiveBackend.cpp: gmlrt::ApplyLive / RevertLive / DecompileLive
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
