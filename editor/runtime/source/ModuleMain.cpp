// RunnerEditor: generic YYToolkit v5 runtime telemetry and inspection.
// No game-specific objects/globals, patches, eval, asset replacement, or UI hooks.
// RunnerCE-<pid> adds RValue/CInstance addresses for the Cheat Engine dissector; CE does any writing.
// RunnerMutate-<pid> (ROADMAP 13, Tier B) applies explicit, guarded scalar writes from Runner
// Studio: session nonce, expected-value check, same-turn readback. RUNNER_EDITOR_WRITES=0 disables it.
#include <winsock2.h> // before any Windows.h (TcpRelay)
#include <YYToolkit/YYTK_Shared.hpp>
#include "RuntimeBridge.hpp"
#include "TcpRelay.hpp"
#include "InspectorBridge.hpp"
#include "InspectorSampler.hpp"
#include "ScalarWriter.hpp"
#include "LiveCode.hpp"
#include "AutomationBackend.hpp"
#include "../../../modloader/include/gml_runtime.hpp"
#include "../../../modloader/yyc_interop/include/script_hooks.hpp"
#include <bcrypt.h>
#include <atomic>
#include <cstring>
using namespace Aurie;
using namespace YYTK;
using namespace RunnerEditor;

static YYTKInterface* g_Yytk = nullptr;
// Process-lifetime allocation by design: pinning protects in-flight callback/worker
// instructions even when Aurie unloads a module while the game thread is parked.
static RuntimeBridge* g_Bridge = nullptr;
static InspectorBridge* g_Inspector = nullptr;
static InspectorBridge* g_CheatEngine = nullptr; // RunnerCE-<pid>: same sampler, RValue addresses for CE
static TcpRelay* g_Relay = nullptr; // Wine/Proton only: loopback relay for native Linux editors
static InspectorBridge* g_Mutate = nullptr; // RunnerMutate-<pid>: Tier B scalar writes
static InspectorBridge* g_Live = nullptr;   // RunnerLive-<pid>: authorized live GML replacement
static InspectorBridge* g_Auto = nullptr;   // RunnerAuto-<pid>: opt-in game automation
static ScalarWriter* g_Writer = nullptr;    // game-thread only after registration
static LiveCodeWriter* g_LiveWriter = nullptr;
static GameAutomationBackend* g_AutoBackend = nullptr;
static AutomationController* g_Automation = nullptr;
static std::shared_ptr<InspectJob> g_AutoPending; // an in-flight wait; completed on EVENT_FRAME
static AurieModule* g_Module = nullptr;
static bool g_AutoStarted = false;
static bool g_MutateStarted = false;
static bool g_InspectorStarted = false; // fixed before callback registration
static bool g_CheatEngineStarted = false;
static bool g_InspectorFault = false; // established game-thread only
static bool g_TelemetryFault = false; // independent from inspector failure
static std::atomic<bool> g_Stopping{true};
static std::atomic<DWORD> g_GameThread{0};
static std::atomic<uint32_t> g_ActiveCallbacks{0};
static std::atomic<uint64_t> g_Events{0};
static thread_local bool g_InCallback = false;
static uint64_t g_LastSample = 0; // accessed only by the established game callback thread

// Queried once, on the first sample: the runner type cannot change during a process.
static RunnerType g_RunnerType = RunnerType::Unknown;
static bool g_RunnerTypeQueried = false;

// The script panel reads only this process-wide GmScriptHooks snapshot; it has no VM/YYC path.
static void CopyScriptCount(const gm::CallCount& count, void* user) {
    auto& sample = *static_cast<Snapshot*>(user);
    if (sample.scriptCount == MaxScriptCounts || !count.name) return;
    auto& out = sample.scripts[sample.scriptCount++];
    size_t length = 0;
    while (length < sizeof(out.name) - 1 && count.name[length]) ++length;
    memcpy(out.name, count.name, length); out.name[length] = '\0';
    out.calls = count.calls; out.address = count.address;
}

static void Sample() {
    Snapshot sample{};
    sample.inspectVariables = g_InspectorStarted;
    if (!g_RunnerTypeQueried) {
        g_RunnerTypeQueried = true;
        RValue compiled;
        if (AurieSuccess(g_Yytk->CallBuiltinEx(compiled, "code_is_compiled", nullptr, nullptr, {})))
            g_RunnerType = compiled.ToBoolean() ? RunnerType::YYC : RunnerType::VM;
    }
    sample.runnerType = g_RunnerType;
    sample.writeScalars = g_MutateStarted && ScalarBackendFor(g_RunnerType) != nullptr;
    // Do not advertise until this exact runner can link code and its in-process compiler is ready.
    std::string liveError;
    sample.liveCode = g_Live && g_LiveWriter && GmlRuntimeLiveBackend().Ready(liveError);
    sample.events = g_Events.load(std::memory_order_relaxed);
    RValue room, name;
    if (AurieSuccess(g_Yytk->GetBuiltin("room", nullptr, NULL_INDEX, room)) &&
        AurieSuccess(g_Yytk->CallBuiltinEx(name, "room_get_name", nullptr, nullptr, {room})) &&
        name.m_Kind == VALUE_STRING) {
        const std::string text = name.ToString();
        // Reject oversized strings rather than splitting UTF-8 or growing the wire frame.
        if (text.size() <= 512) {
            memcpy(sample.room, text.data(), text.size());
            sample.room[text.size()] = '\0';
            sample.hasRoom = true;
        }
    }
    sample.sampledAt = EpochMilliseconds();
    sample.sampledTick = GetTickCount64();
    gm::VisitCallCounts(&CopyScriptCount, &sample);
    g_Bridge->Publish(sample); // POD only: no engine pointers cross into the worker.
}
// Like the existing generic YYTK probe, keep SEH in a frame without C++ destructors.
static bool SampleProtected() {
    __try { Sample(); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static void Serve(InspectorBridge* bridge);
static void ServeMutations();
static void ServeLive();
static void ServeAutomationFrame();
static bool AutomationEnabled();
static bool g_DeferredInit = false, g_StartCompiler = false;
// Hooks and the CLR start on the game thread, never in ModuleInitialize: there the game's main
// thread already runs, and on YYC call counting creates up to 64 inline detours. Aurie freezes
// the other threads while it creates a hook; with the main thread frozen inside a heap
// allocation (steam_api) that deadlocked this plugin's init in about one launch in three
// (Dwarf Eats Mountain, Wine 11). The CLR starts after the hooks so its start-up threads are not
// frozen mid-allocation either.
static void DeferredInit() {
    g_DeferredInit = true;
    gm::EnableCallCounting();
    // draw_text hooks need the runner's built-in table and are created on the established game
    // thread. No automation request can execute before the EVENT_FRAME callback consumes it.
    if (g_AutoBackend && g_Automation) g_AutoBackend->Install(&g_Automation->Text());
    if (g_StartCompiler) gmlrt::StartCompiler();
}
static void CodeCallback(FWCodeEvent&) {
    if (g_Stopping.load(std::memory_order_acquire) || g_InCallback) return;
    const DWORD current = GetCurrentThreadId();
    DWORD expected = 0;
    g_GameThread.compare_exchange_strong(expected, current);
    if (g_GameThread.load() != current) return; // never read runner state on another thread
    g_ActiveCallbacks.fetch_add(1);
    if (g_Stopping.load(std::memory_order_acquire)) {
        g_ActiveCallbacks.fetch_sub(1); return;
    }
    g_InCallback = true;
    if (!g_DeferredInit) DeferredInit();
    g_Events.fetch_add(1, std::memory_order_relaxed);
    const uint64_t now = GetTickCount64();
    if (!g_TelemetryFault && (!g_LastSample || now - g_LastSample >= 250)) {
        g_LastSample = now;
        try {
            if (!SampleProtected()) g_TelemetryFault = true;
        } catch (...) {
            // Stop sampling, leaving the last cached snapshot to age out. No console
            // output, filesystem operations, or worker management on the game thread.
            g_TelemetryFault = true;
        }
    }
    if (g_InspectorStarted) Serve(g_Inspector);
    if (g_CheatEngineStarted) Serve(g_CheatEngine);
    if (g_MutateStarted) ServeMutations();
    if (g_LiveWriter) g_LiveWriter->ExpireLease(now);
    if (g_Live) ServeLive();
    g_InCallback = false;
    g_ActiveCallbacks.fetch_sub(1);
}
static void Serve(InspectorBridge* bridge) {
    {
        if (auto job = bridge->Take()) {
            InspectResponse response;
            try {
                auto request = job->request;
                request.writes = bridge == g_Inspector && g_MutateStarted && ScalarBackendFor(g_RunnerType) != nullptr;
                if (!g_InspectorFault) g_InspectorFault = !SampleInspector(g_Yytk,request,response);
                else {
                    response.request=job->request; response.pid=GetCurrentProcessId();
                    response.sampledAt=EpochMilliseconds(); response.sampledTick=GetTickCount64();
                    response.error="Inspector disabled after an unsafe runner read";
                }
                bridge->Complete(job,std::move(response));
            } catch (...) {
                // Allocation/adapter failure cannot strand the callback reentrancy
                // guard or stop telemetry. Complete the job as an expired response.
                g_InspectorFault=true;
                job->stage.store(InspectJob::Expired); SetEvent(job->done);
            }
        }
    }
}
// Game thread only. Writer never throws; the encoder only allocates.
static void ServeMutations() {
    if (auto job = g_Mutate->Take()) {
        try { g_Mutate->Complete(job, EncodeMutateResponse(g_Writer->Handle(g_Yytk, g_RunnerType, job->mutate))); }
        catch (...) { job->stage.store(InspectJob::Expired); SetEvent(job->done); }
    }
}
static void ServeLive() {
    if (auto job = g_Live->Take()) {
        try { g_Live->Complete(job, EncodeLiveResponse(g_LiveWriter->Handle(g_RunnerType, job->live, GetTickCount64()))); }
        catch (...) { job->stage.store(InspectJob::Expired); SetEvent(job->done); }
    }
}
// EVENT_FRAME is dispatched by the pinned YYToolkit fork after drawing/Present. This is the only
// place automation reads or changes runner state: a key action is therefore consumed once per
// frame, draw text is double-buffered after it was drawn, and a wait is sampled once per frame.
static void ServeAutomationFrame() {
    if (!g_AutoStarted || !g_Automation || !g_Auto) return;
    const uint64_t now = GetTickCount64();
    try {
        std::string reply;
        if (g_AutoPending) {
            if (g_AutoPending->abandoned.load(std::memory_order_acquire)) { g_Automation->Abandon(); g_AutoPending.reset(); }
            else if (g_Automation->Tick(now, reply)) { g_Auto->Complete(g_AutoPending, std::move(reply)); g_AutoPending.reset(); }
        }
        if (!g_AutoPending) if (auto job = g_Auto->Take()) {
            const bool done = g_Automation->Begin(job->automation, now, reply);
            if (done) g_Auto->Complete(job, std::move(reply)); else g_AutoPending = std::move(job);
        }
        g_Automation->FrameBoundary();
    } catch (...) {
        if (g_AutoPending) { g_AutoPending->stage.store(InspectJob::Expired); SetEvent(g_AutoPending->done); g_AutoPending.reset(); }
    }
}
static void FrameCallback(FWFrame&) {
    if (g_Stopping.load(std::memory_order_acquire) || g_InCallback) return;
    const DWORD current = GetCurrentThreadId();
    if (g_GameThread.load(std::memory_order_acquire) != current) return;
    g_ActiveCallbacks.fetch_add(1);
    g_InCallback = true;
    ServeAutomationFrame();
    g_InCallback = false;
    g_ActiveCallbacks.fetch_sub(1);
}
static bool AutomationEnabled() {
    char env[4]{};
    if (GetEnvironmentVariableA("RUNNER_AUTOMATION", env, sizeof(env)) && strcmp(env, "1") == 0) return true;
    wchar_t exe[MAX_PATH * 2]{}; const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    if (!n || n >= MAX_PATH * 2) return false;
    std::wstring path(exe, n); const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return false;
    path.resize(slash); path += L"\\mods\\modloader.ini";
    return GetPrivateProfileIntW(L"editor", L"automation", 0, path.c_str()) == 1;
}
static bool RandomNonce(std::string& nonce) {
    unsigned char random[MutateNonceHex / 2]{};
    if (BCryptGenRandom(nullptr, random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return false;
    static const char hex[] = "0123456789abcdef";
    nonce.clear();
    for (unsigned char byte : random) { nonce += hex[byte >> 4]; nonce += hex[byte & 15]; }
    SecureZeroMemory(random, sizeof(random));
    return true;
}

EXPORTED AurieStatus ModuleInitialize(IN AurieModule* Module, IN const fs::path& ModulePath) {
    UNREFERENCED_PARAMETER(ModulePath);
    if (g_Bridge) return AURIE_MODULE_INITIALIZATION_FAILED; // pinned hot reload is unsupported
    g_Yytk = GetInterface();
    g_Module = Module;
    if (!g_Yytk) return AURIE_MODULE_DEPENDENCY_NOT_RESOLVED;
    short major = 0, minor = 0, patch = 0;
    g_Yytk->QueryVersion(major, minor, patch);
    if (major != 5) return AURIE_MODULE_DEPENDENCY_NOT_RESOLVED;
    // Runner Studio only attaches to the process-wide hook owner. Counts stay entirely
    // behind GmScriptHooks, including its VM/YYC differences and opt-in cost. An older
    // owner still permits the read-only bridge, but cannot advertise any script counts.
    if (!AurieSuccess(gm::Init(Module, g_Yytk))) return AURIE_MODULE_DEPENDENCY_NOT_RESOLVED;
    // Attach to the process-wide compiler/replacement runtime; another plugin may already own it.
    // Optional: without it (an incompatible owner) inspection and writes still work, and the
    // bridge simply never reports liveCode.
    gmlrt::Options runtimeOptions;
    runtimeOptions.startCompiler = false;
    const bool gmlRuntime = AurieSuccess(gmlrt::Init(Module, g_Yytk, runtimeOptions));
    g_StartCompiler = gmlRuntime;
    // Call counting and the compiler start in the first game-thread callback (DeferredInit).
    // Framework interface lookup/registration occur in Aurie's init context. All
    // runner data reads, RValue construction/destruction and conversions are callback-only.
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCWSTR>(&ModuleInitialize), &self)) return AURIE_MODULE_INITIALIZATION_FAILED;
    try { g_Bridge = new RuntimeBridge; }
    catch (...) { return AURIE_MODULE_INITIALIZATION_FAILED; }
    if (!g_Bridge->Start()) return AURIE_MODULE_INITIALIZATION_FAILED;
    // Optional service: failure to create this pipe never disables telemetry v1.
    try { g_Inspector = new InspectorBridge; g_InspectorStarted = g_Inspector->Start(); }
    catch (...) { g_InspectorStarted = false; }
    try { g_CheatEngine = new InspectorBridge(true); g_CheatEngineStarted = g_CheatEngine->Start(); }
    catch (...) { g_CheatEngineStarted = false; }
    // Optional Tier B write service (RUNNER_EDITOR_WRITES=0 disables). Reads never depend on it.
    char writesFlag[4]{};
    GetEnvironmentVariableA("RUNNER_EDITOR_WRITES", writesFlag, sizeof(writesFlag));
    if (strcmp(writesFlag, "0") != 0) {
        try {
            std::string nonce;
            if (RandomNonce(nonce)) {
                g_Writer = new ScalarWriter(nonce);
                g_Mutate = new InspectorBridge(InspectorChannel::Mutate);
                g_MutateStarted = g_Mutate->Start();
                // Live code gets its own nonce: a scalar-write session never authorizes code.
                std::string liveNonce;
                if (gmlRuntime && RandomNonce(liveNonce)) {
                    g_LiveWriter = new LiveCodeWriter(liveNonce, GmlRuntimeLiveBackend());
                    g_Live = new InspectorBridge(InspectorChannel::Live);
                    if (!g_Live->Start()) { delete g_Live; g_Live = nullptr; }
                }
                if (!g_MutateStarted) { delete g_Mutate; g_Mutate = nullptr; }
            }
        } catch (...) { g_MutateStarted = false; }
    }
    // Game automation is deliberately off by default. Unlike scalar writes, enabling it has no
    // relationship to RUNNER_EDITOR_WRITES: users opt in with [editor] automation=1 or the exact
    // RUNNER_AUTOMATION=1 environment variable, then each pipe session explicitly enables input
    // and/or eval. Its bridge is started before the relay so Linux gets the same authenticated path.
    if (AutomationEnabled()) {
        try {
            g_AutoBackend = new GameAutomationBackend(g_Yytk, g_Module, &g_RunnerType);
            g_Automation = new AutomationController(*g_AutoBackend);
            g_Auto = new InspectorBridge(InspectorChannel::Automation);
            g_AutoStarted = g_Auto->Start();
            if (!g_AutoStarted) { delete g_Auto; g_Auto = nullptr; }
        } catch (...) { g_AutoStarted = false; }
    }
    // Optional, Wine only (RUNNER_EDITOR_RELAY=0 disables): failure leaves the pipes untouched.
    char relayFlag[4]{};
    GetEnvironmentVariableA("RUNNER_EDITOR_RELAY", relayFlag, sizeof(relayFlag));
    if (RunningUnderWine() && strcmp(relayFlag, "0") != 0) {
        try {
            g_Relay = new TcpRelay;
            if (g_Relay->Start())
                DbgPrintEx(LOG_SEVERITY_INFO, "[RunnerEditor] Wine relay on 127.0.0.1:%u, registry %S",
                    static_cast<unsigned>(g_Relay->Port()), g_Relay->RegistryFile().c_str());
            else {
                DbgPrintEx(LOG_SEVERITY_WARNING, "[RunnerEditor] Wine relay not started: %s", g_Relay->Failure());
                delete g_Relay; g_Relay = nullptr;
            }
        }
        catch (...) { g_Relay = nullptr; }
    }
    const auto status = g_Yytk->CreateCallback(Module, EVENT_OBJECT_CALL, CodeCallback, 0);
    if (!AurieSuccess(status)) { if (g_Relay) g_Relay->Stop(); if (g_Auto) g_Auto->Stop(); if (g_Live) g_Live->Stop(); if (g_Mutate) g_Mutate->Stop(); if (g_CheatEngine) g_CheatEngine->Stop(); if (g_Inspector) g_Inspector->Stop(); g_Bridge->Stop(); return status; }
    if (g_AutoStarted) {
        const auto frameStatus = g_Yytk->CreateCallback(Module, EVENT_FRAME, FrameCallback, 0);
        if (!AurieSuccess(frameStatus)) { g_Auto->Stop(); g_AutoStarted = false; }
    }
    g_Stopping.store(false, std::memory_order_release);
    return AURIE_SUCCESS;
}

EXPORTED AurieStatus ModuleUnload(IN AurieModule* Module, IN const fs::path& ModulePath) {
    UNREFERENCED_PARAMETER(Module); UNREFERENCED_PARAMETER(ModulePath);
    g_Stopping.store(true, std::memory_order_release);
    // YYTK's ModuleOperationCallback already removes this module's registrations
    // before ModuleUnload. Do NOT mutate its unprotected callback vector ourselves.
    // A parked/in-flight game callback cannot be forcibly joined: retain the pinned
    // code and cache instead. Worker Stop is independently bounded and cancellable.
    if (g_Relay) g_Relay->Stop(); // pipe client: stop before the pipe servers
    if (g_Automation && g_AutoPending && g_GameThread.load() == GetCurrentThreadId()) {
        std::string ignored; g_Automation->End("gameExit", ignored);
    }
    if (g_Auto) g_Auto->Stop();
    if (g_LiveWriter && g_GameThread.load() == GetCurrentThreadId()) g_LiveWriter->RevertAll();
    if (g_Live) g_Live->Stop();
    if (g_Mutate) g_Mutate->Stop();
    if (g_CheatEngine) g_CheatEngine->Stop();
    if (g_Inspector) g_Inspector->Stop();
    if (g_Bridge) g_Bridge->Stop();
    return AURIE_SUCCESS;
}
