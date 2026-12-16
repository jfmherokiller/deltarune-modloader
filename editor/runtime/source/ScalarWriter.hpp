#pragma once
// Game-thread half of Tier B scalar writes (ROADMAP 13). The protocol, parsing and
// writability rules are in ScalarWrite; this file owns the engine access behind a
// backend-agnostic seam so VM and YYC runners can diverge without touching the transport.
#include "ScalarWrite.hpp"
#include "RuntimeBridge.hpp"
#include <array>
namespace YYTK { struct YYTKInterface; struct CInstance; }
namespace RunnerEditor {
struct ScalarTarget {
    YYTK::CInstance* instance = nullptr; // global namespace instance, or the resolved instance
    int32_t id = -1;                     // -1 for globals
    bool global = true;
};
// One runner family's route for reading and writing a single scalar. Implementations run on
// the established game thread only and must not retain RValue pointers past the call.
class ScalarBackend {
public:
    virtual ~ScalarBackend() = default;
    virtual const char* Name() const = 0; // reported to the editor with every write result
    // Present value exactly as the inspector would display it (DisplayRunnerValue).
    virtual bool Read(YYTK::YYTKInterface* yytk, const ScalarTarget& target, const MutateRequest& request,
        InspectItem& value, const char*& error) = 0;
    virtual bool Write(YYTK::YYTKInterface* yytk, const ScalarTarget& target, const MutateRequest& request,
        const ScalarValue& value, const char*& error) = 0;
};
// nullptr when this runner type has no backend (unknown runner: writes are refused).
ScalarBackend* ScalarBackendFor(RunnerType runner);

class ScalarWriter {
public:
    explicit ScalarWriter(const std::string& nonce) : nonce_(nonce) {}
    // Game thread only. Never throws; an SEH fault mid-write reports outcome "unknown" and
    // disables further writes for this process.
    MutateResponse Handle(YYTK::YYTKInterface* yytk, RunnerType runner, const MutateRequest& request);
    // Test seam: a backend other than ScalarBackendFor(runner).
    void OverrideBackend(ScalarBackend* backend) { override_ = backend; overridden_ = true; }
private:
    void Apply(YYTK::YYTKInterface* yytk, ScalarBackend* backend, const MutateRequest& request, MutateResponse& response);
    static bool Protected(ScalarWriter* self, YYTK::YYTKInterface* yytk, ScalarBackend* backend, const MutateRequest* request, MutateResponse* response);
    const MutateResponse* Find(const std::string& requestId) const;
    void Remember(const MutateResponse& response);
    std::string nonce_;
    std::array<MutateResponse, 64> recent_{}; // results by request ID: dedupe + status reconciliation
    size_t next_ = 0;
    bool fault_ = false, overridden_ = false;
    ScalarBackend* override_ = nullptr;
};
}
