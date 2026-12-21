#pragma once
#include "RuntimeBridge.hpp"
#include "InspectorProtocol.hpp"
#include "ScalarWrite.hpp"
#include "LiveCode.hpp"
#include "Automation.hpp"
#include <atomic>
#include <memory>
namespace RunnerEditor {
std::wstring InspectorPipeName(DWORD pid);
std::wstring CheatEnginePipeName(DWORD pid); // address-bearing, length-prefixed frames
std::wstring MutatePipeName(DWORD pid);      // Tier B scalar writes (ROADMAP 13)
std::wstring LivePipeName(DWORD pid);        // Tier E live GML replacement (ROADMAP 16)
std::wstring AutomationPipeName(DWORD pid);  // game automation (ROADMAP 69), opt-in
// Inspect: read-only pages. CheatEngine: same pages with addresses. Mutate: write/session/status
// lines (ScalarWrite.hpp); the job carries a parsed MutateRequest and an encoded reply.
// Automation: Automation.hpp lines; a `wait` job stays dispatched on the game thread for up to its
// timeout, so its deadline is the wait's timeout plus AutoWaitSlackMs.
enum class InspectorChannel { Inspect, CheatEngine, Mutate, Live, Automation };
struct InspectJob {
    enum Stage { Queued, Dispatched, Ready, Expired };
    InspectRequest request;
    uint64_t deadline = 0;
    std::atomic<Stage> stage{Queued};
    InspectResponse response;
    MutateRequest mutate;     // Mutate channel only
    std::string mutateReply;  // Mutate channel only: EncodeMutateResponse output
    LiveRequest live;         // Live channel only
    std::string liveReply;    // Live channel only: EncodeLiveResponse output
    AutoRequest automation;   // Automation channel only (its reply goes in mutateReply)
    std::atomic<bool> abandoned{false}; // the worker gave up on the client (disconnect, deadline)
    std::atomic<bool> delivered{false}; // the worker finished writing the reply
    HANDLE done = nullptr;
    InspectJob();
    ~InspectJob();
};
// Data-only transport: no YYTK dependency, no engine work on the worker.
class InspectorBridge {
public:
    explicit InspectorBridge(bool cheatEngine = false);
    explicit InspectorBridge(InspectorChannel channel);
    ~InspectorBridge();
    InspectorBridge(const InspectorBridge&) = delete;
    InspectorBridge& operator=(const InspectorBridge&) = delete;
    bool Start();
    bool Stop();
    std::shared_ptr<InspectJob> Take(); // game-thread, non-blocking, expiry recheck
    void Complete(const std::shared_ptr<InspectJob>& job, InspectResponse response);
    void Complete(const std::shared_ptr<InspectJob>& job, std::string mutateReply); // mutation/live encoded reply
    // A dispatched mutation's outcome is decided by the game thread even if the transport
    // gives up waiting; the worker then answers "unknown" and the client reconciles via status.
private:
    struct State;
    State* state_;
    static unsigned __stdcall Worker(void*);
};
}
