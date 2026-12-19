#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <cstdint>
#include <string>
namespace RunnerEditor {
constexpr size_t MaxMessageBytes = 4096;
constexpr size_t MaxScriptCounts = 48;
struct ScriptCountSnapshot {
    char name[129]{};
    uint64_t calls = 0, address = 0;
};
// From the GML built-in code_is_compiled(): YYC runners run native code, VM runners bytecode.
enum class RunnerType : uint8_t { Unknown, VM, YYC };
struct Snapshot {
    char room[513]{};
    bool hasRoom = false;
    bool inspectVariables = false; // Advertise only after independent inspector starts.
    bool writeScalars = false;     // Tier B write pipe started and this runner type has a backend.
    bool liveCode = false;         // Tier E runtime compiler + replacement backend are ready.
    uint8_t scriptCount = 0;
    ScriptCountSnapshot scripts[MaxScriptCounts]{};
    RunnerType runnerType = RunnerType::Unknown;
    uint64_t events = 0, sampledAt = 0, sampledTick = 0;
};
uint64_t EpochMilliseconds();
std::wstring PipeName(DWORD pid);
// Data-only cache and local transport; this translation unit NEVER uses YYTK.
class RuntimeBridge {
public:
    RuntimeBridge();
    ~RuntimeBridge();
    RuntimeBridge(const RuntimeBridge&) = delete;
    RuntimeBridge& operator=(const RuntimeBridge&) = delete;
    bool Start();
    bool Stop(); // <=1500ms join; false means resources are retained, never freed under worker.
    void Publish(const Snapshot& snapshot);
private:
    struct State;
    State* state_;
    static unsigned __stdcall Worker(void* context);
};
}
