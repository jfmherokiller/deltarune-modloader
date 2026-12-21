// gml_runtime.hpp - run GML source in a live GameMaker game, VM or YYC, through ONE runtime per
// game process (ROADMAP 46).
//
//   gmlrt::Init(module, yytk);                  // ModuleInitialize or later: attach or create
//   // game thread (a YYTK callback), once gmlrt::CompilerState() == gmlrt::CompilerReady:
//   RValue result; std::string err;
//   if (!gmlrt::CompileAndRun("global.x = 5; return x;", self, result, err)) log(err);
//
// Three stages, each usable on its own:
//   1. compile  GML -> linkable object (.gmlo text) by the in-process compiler: the managed export
//               LooseModCompiler.RuntimeExports.CompileLive (Underanalyzer, the same code as the
//               GmlObjectCompiler CLI) in the .NET runtime shipped in <game>/mods/tools/compiler.
//               Names (built-ins, scripts, assets) come from the running game, so names that only
//               loose mods or plugins add compile (ROADMAP 44); only the code generation profile
//               (GameMaker version, flags) is read from the data.win, once, and cached. Older
//               compilers: CompileObject against the data.win on disk.
//   2. link     gmlo::Linker (gmlo_link.hpp) resolves every name against the live runner. The
//               runner kind is detected there (YYTK IsYYCRunner); on YYC, compiled-script calls
//               are lowered to script_execute. Nothing else differs between the runners.
//   3. run      the runner's own Code_Execute through YYTK ExecuteCodeObject, SEH-guarded.
// Compiled+linked code is cached by source text: running the same snippet again neither
// recompiles nor allocates. Linked code is never freed (see gmlo_link.hpp).
//
// One runtime per process: the first plugin whose gmlrt::Init runs creates it (it hosts the CLR
// and owns the linker with its link cache and the runner string table) and publishes it as the
// Aurie interface "GmlRuntime"; every later plugin's gmlrt::Init finds that interface and
// attaches. hostfxr cannot host a second CLR in one process anyway, and a second linker would
// append the same strings to the runner's table again. This header is the client; the
// implementation is modloader/gml_runtime/source/GmlRuntime.cpp + ClrHost.cpp, which every user
// compiles in (modloader/gml_runtime/README.md), so whichever plugin loads first can own it.
//
// Interface rules (as GmScriptHooks): new methods go at the end of GmlRuntimeInterface only and
// raise InterfaceMinor. gmlo::Linked (gmlo_link.hpp) is part of the interface: read its fields,
// never free it.
//
// Live replacement (interface 1.1, ROADMAP 42): an existing script or code entry runs linked code
// instead of its own, and can be reverted.
//   int id = gmlrt::ApplyLive("scr_foo", "return argument0 * 10;", err);          // a script
//   int ev = gmlrt::ApplyLive("gml_Object_obj_foo_Step_0", "x += 1;", err);         // an event
//   gmlrt::RevertLive(id, err);                                                    // undo
//   - Scripts ("scr_foo", "gml_Script_scr_foo") go through GmScriptHooks (script_hooks.hpp,
//     gm::Replace): the linked code is a replacement there, so the chain/decline rules,
//     observers and post-hooks apply as for a C++ replacement. It runs as the function's body
//     through the runner's VM::Exec with the call's self/other and arguments (argument0..,
//     argument[i], argument_count); its `return` is the call's result. Calls from bytecode,
//     from native code and (YYC) from compiled code are all covered.
//   - Every other gml_* name (object events, gml_GlobalScript_*) is a code entry: its CCode is
//     pointed at the linked buffer (VMBuffer, locals, arguments; the YYC compiled function is
//     cleared, so Code_Execute takes the VM path) and restored on revert. Found by name in the
//     runner's CCode list.
//   - Several live replacements of one target stack: the newest runs; reverting any of them
//     leaves the newest remaining one (or the original) in place.
//   - The source is a function/event body; it may declare functions (each becomes a new runner
//     script, gmlo_link.hpp RunnerScripts) and use any name the running game has.
//
// Live decompilation (interface 1.2, ROADMAP 68): the code a VM game runs for a script or code
// entry, as GML.
//   std::string gml, err; gmlrt::DecompileInfo info;
//   if (gmlrt::DecompileLive("gml_Object_obj_foo_Step_0", gml, err, &info)) ...
//   - The bytecode is the runner's current buffer, copied after validating the CCode, its VMBuffer
//     and the length; a code entry patched by a live replacement gives the replacement, a script
//     with a live replacement (ApplyLive) gives that replacement's body, a script that another
//     plugin replaced natively (gm::Replace) is refused. A script (gml_Script_x) decompiles as its
//     whole script file (the gml_GlobalScript_* entry that declares it).
//   - modloader/include/gmlo_unlink.hpp turns the bytes into a linkable object with the runner's
//     names (runner_names.hpp); the in-process compiler's DecompileLive export (Underanalyzer)
//     turns that into GML, with the live compile context's profile and names: no data.win.
//   - VM only. On YYC (native game code) it fails with an explanation.
// Threads: Compile/Load/Run/CompileAndRun/Ready and the live calls on the game thread only (a
// YYTK callback; they touch the runner). Init, StartCompiler, CompilerState, CompileObject and
// ManagedFunction on any, except that with the live context a snippet naming an asset compiles
// only on the game thread (asset_get_index); elsewhere it fails with a "game thread" error. Design and limits: compiler/RUNTIME_COMPILER.md, "Runtime GML API".
#pragma once
#include <gmlo_link.hpp>
#include <string>

namespace gmlrt
{
	using namespace YYTK;

	constexpr const char* InterfaceName = "GmlRuntime";
	constexpr short InterfaceMajor = 1, InterfaceMinor = 2;

	// LooseModCompiler.RuntimeExports.CompileObject: (data.win path, code name, gml, out, capacity) ->
	// .gmlo text length in bytes, or -(error length) - 1 with the error text in `out`. Thread-safe.
	using CompileObjectFn = int (*)(const char* dataPath, const char* codeName, const char* gml, char* out, int capacity);
	inline constexpr const char* kCompilerType = "LooseModCompiler.RuntimeExports, LooseModCompiler";
	inline constexpr const char* kCompileObject = "CompileObject";

	// Live compile context (ROADMAP 44, compiler/RUNTIME_COMPILER.md "Live compile context"): the
	// compiler asks the running game for names through a LiveLookupFn the runtime passes in, so
	// names that only loose mods or plugins add compile. Kinds: built-in function (1 = yes), script
	// by its script-table name (out[0] = index), non-script asset (out[0] = index, out[1] =
	// asset_get_type value). Negative = cannot answer on this thread (assets: game thread only).
	enum LiveLookupKind : int { LookupBuiltinFunction = 0, LookupScript = 1, LookupAsset = 2 };
	using LiveLookupFn = int (*)(int kind, const char* name, int* out);
	// SetLiveContext: (data.win path, profile cache path, lookup, out, capacity) -> description
	// length, or -(error length) - 1. The data.win is read only when the cached code generation
	// profile is missing or stale. CompileLive: CompileObject against that context.
	using SetLiveContextFn = int (*)(const char* dataPath, const char* cachePath, LiveLookupFn lookup, char* out, int capacity);
	using CompileLiveFn = int (*)(const char* codeName, const char* gml, char* out, int capacity);
	inline constexpr const char* kSetLiveContext = "SetLiveContext";
	inline constexpr const char* kCompileLive = "CompileLive";

	// The CLR is started once per process by the first StartCompiler(), on a worker thread
	// (~100 ms, plus loading the compile context).
	enum CompilerStateValue : int { CompilerFailed = -1, CompilerNotStarted = 0, CompilerStarting = 1, CompilerReady = 2 };

	// Text out of the runtime (an error, .gmlo text, info): `len` bytes, not NUL-terminated.
	// Keeps std::string off the interface.
	using TextFn = void (*)(void* user, const char* text, size_t len);

	struct Stats
	{
		int compilerState = CompilerNotStarted;
		bool ready = false;              // linker created (this YYToolkit has ExecuteCodeObject)
		bool yyc = false;
		size_t linkedObjects = 0;        // CCode objects the linker made (each distinct object once)
		size_t cachedSources = 0;        // entries in the Compile cache
		uint32_t runnerStrings = 0;      // the runner's string count when the table was found
		uint32_t strings = 0;            // current count (runnerStrings + appended)
		const void* image = nullptr;     // the runner's data.win image
		void* stringTableSlot = nullptr; // where the runner keeps its string table pointer
		void* ownerModule = nullptr;     // HMODULE of the plugin that created the runtime
	};

	// Live replacement counters (interface 1.1).
	struct LiveStats
	{
		size_t activeScripts = 0;        // live script replacements (gm::Replace registrations)
		size_t activeCode = 0;           // live code-entry replacements (events, ...)
		size_t patchedCode = 0;          // code entries that currently run linked code
		size_t codeEntries = 0;          // entries in the runner's CCode list (0 = not read yet)
		uint64_t applied = 0, reverted = 0;
		uint64_t scriptRuns = 0;         // calls of replaced scripts that ran linked code
	};

	// What DecompileLive decompiled (interface 1.2). POD: it crosses plugin boundaries.
	struct DecompileInfo
	{
		char entry[256] = {};            // the code entry decompiled (a script's gml_GlobalScript_*, or a live body)
		uint32_t bytes = 0;              // bytecode length
		uint64_t digest = 0;             // xxh64 of the copied bytecode
		int liveId = 0;                  // > 0: the code is this live replacement (gmlrt::ApplyLive)
		bool body = false;               // true: a live script replacement's body (no function header)
		bool replacementsUnknown = false;// the shared script hooks predate replacement counts (1.4)
	};

	// The shared runtime. Plugins call it through the wrappers below.
	struct GmlRuntimeInterface : Aurie::AurieInterfaceBase
	{
		// False (with `err`) when this YYToolkit cannot run code objects. Creates the linker.
		virtual bool Ready(TextFn err, void* user) = 0;
		// Starts the CLR and loads the compile context on a worker thread; once per process.
		virtual void StartCompiler() = 0;
		virtual int CompilerState() = 0;
		// The compile-context result ("context live VM, GMS ...", or "context VM"/"context YYC" for
		// the data.win context) or why the compiler failed.
		virtual void CompilerInfo(TextFn out, void* user) = 0;
		// The data.win used as compile context, and the compiler folder (UTF-8).
		virtual const char* DataWin() = 0;
		virtual const char* CompilerDir() = 0;
		// Another [UnmanagedCallersOnly] export of the hosted runtime ("Namespace.Type, Assembly").
		// Null until CompilerState() is CompilerReady.
		virtual void* ManagedFunction(const char* type, const char* method, TextFn err, void* user) = 0;
		// GML source -> .gmlo text (`out` gets the text on success, the error otherwise). Any thread
		// (live context: asset names only on the game thread).
		virtual bool CompileObject(const char* source, const char* name, TextFn out, void* user) = 0;
		// Compile + link, cached by (name, source). Empty name = gml_GlobalScript_gmlrt_<n>.
		virtual gmlo::Linked* Compile(const char* source, const char* name, TextFn err, void* user) = 0;
		// Links prebuilt .gmlo text (GmlObjectCompiler output); identical objects link once.
		virtual gmlo::Linked* Load(const char* gmloText, TextFn err, void* user) = 0;
		// Runs linked code as self/other; null self = the global instance, null other = self.
		virtual bool Run(gmlo::Linked* code, CInstance* self, CInstance* other, RValue* result, TextFn err, void* user) = 0;
		virtual bool CompileAndRun(const char* source, CInstance* self, CInstance* other, RValue* result, TextFn err, void* user) = 0;
		virtual void GetStats(Stats& out) = 0;
		// 1.1
		// Runs linked code as a function body: argc/args are its arguments (the array stays the
		// caller's; argument writes are copied back into it). `result` gets what it returns.
		virtual bool RunScript(gmlo::Linked* code, CInstance* self, CInstance* other, int argc, RValue* args,
			RValue* result, TextFn err, void* user) = 0;
		// Live replacement of a script or code entry (see the top of this file); > 0 = its id.
		virtual int Replace(const char* target, gmlo::Linked* code, TextFn err, void* user) = 0;
		virtual bool Revert(int id, TextFn err, void* user) = 0;
		virtual void GetLiveStats(LiveStats& out) = 0;
		// 1.2
		// The running VM code of a script or code entry as GML (`out` gets the GML, or the error).
		virtual bool Decompile(const char* target, TextFn out, void* user, DecompileInfo* info) = 0;
	};

	// Used only by the plugin that creates the runtime.
	struct Options
	{
		std::wstring compilerDir;   // default <exe folder>\mods\tools\compiler
		std::string dataWin;        // default: the -game argument, else data.win (cwd)
		bool startCompiler = true;  // call StartCompiler() (Load/Run of .gmlo need no CLR)
		// Names from the running game (ROADMAP 44) when the compiler supports it; false, or the
		// environment variable GMLRT_CONTEXT=datawin, compiles against the data.win on disk.
		bool liveContext = true;
	};

	namespace detail
	{
		struct ClientState
		{
			GmlRuntimeInterface* shared = nullptr;
			short minor = 0;   // the shared runtime's InterfaceMinor
			bool owner = false;
		};
		inline ClientState& C() { static ClientState s; return s; }
		// GmlRuntime.cpp: creates this process's runtime and publishes it.
		GmlRuntimeInterface* CreateOwner(Aurie::AurieModule* module, YYTKInterface* yytk, const Options& options);
		inline void ToString(void* user, const char* text, size_t len) { static_cast<std::string*>(user)->assign(text, len); }
		inline GmlRuntimeInterface* Need(std::string& err)
		{
			if (!C().shared) err = "gmlrt::Init was not called";
			return C().shared;
		}
		// The shared runtime if it has the 1.1 calls (live replacement), else nullptr with `err`.
		inline GmlRuntimeInterface* NeedLive(std::string& err)
		{
			GmlRuntimeInterface* r = Need(err);
			if (r && C().minor < 1)
			{
				err = "the GmlRuntime owner (an older plugin loaded first) has no live replacement (interface 1.0)";
				return nullptr;
			}
			return r;
		}
	}

	// Attaches to the process's runtime, or creates and publishes it if no plugin has yet.
	inline Aurie::AurieStatus Init(Aurie::AurieModule* module, YYTKInterface* yytk, const Options& options = {})
	{
		auto& c = detail::C();
		if (!c.shared)
		{
			Aurie::AurieInterfaceBase* existing = nullptr;
			if (AurieSuccess(Aurie::ObGetInterface(InterfaceName, existing)) && existing)
			{
				short major = 0, minor = 0, patch = 0;
				existing->QueryVersion(major, minor, patch);
				if (major != InterfaceMajor) return Aurie::AURIE_INVALID_PARAMETER;
				c.shared = static_cast<GmlRuntimeInterface*>(existing);
				c.minor = minor;
			}
			else if ((c.shared = detail::CreateOwner(module, yytk, options)))
			{
				c.owner = true;
				c.minor = InterfaceMinor;
			}
			else
				return Aurie::AURIE_EXTERNAL_ERROR;
		}
		if (options.startCompiler) c.shared->StartCompiler();
		return Aurie::AURIE_SUCCESS;
	}

	inline GmlRuntimeInterface* Shared() { return detail::C().shared; }
	// True when this plugin created the runtime; false when it attached to another plugin's.
	inline bool OwnsRuntime() { return detail::C().owner; }

	inline void StartCompiler() { if (auto* r = Shared()) r->StartCompiler(); }
	inline int CompilerState() { auto* r = Shared(); return r ? r->CompilerState() : CompilerNotStarted; }
	inline std::string CompilerInfo()
	{
		std::string s;
		if (auto* r = Shared()) r->CompilerInfo(detail::ToString, &s);
		return s;
	}
	inline std::string DataWin() { auto* r = Shared(); return r ? r->DataWin() : ""; }
	inline Stats GetStats() { Stats s; if (auto* r = Shared()) r->GetStats(s); return s; }

	// False (with `err`) when this YYToolkit cannot run code objects (game thread).
	inline bool Ready(std::string& err) { auto* r = detail::Need(err); return r && r->Ready(detail::ToString, &err); }
	inline bool IsYYC() { std::string e; return Ready(e) && GetStats().yyc; }

	inline void* ManagedFunction(const char* type, const char* method, std::string& err)
	{
		auto* r = detail::Need(err);
		return r ? r->ManagedFunction(type, method, detail::ToString, &err) : nullptr;
	}

	// GML source -> .gmlo object (no runner access; any thread).
	inline bool CompileObject(const std::string& source, const std::string& name, gmlo::Object& obj, std::string& err)
	{
		auto* r = detail::Need(err);
		std::string text;
		if (!r) return false;
		if (!r->CompileObject(source.c_str(), name.c_str(), detail::ToString, &text)) { err = text; return false; }
		return gmlo::Parse(text, obj, err);
	}

	// Compiles and links `source` (game thread). Cached by source text (and name); `name`
	// defaults to gml_GlobalScript_gmlrt_<n>. Returns nullptr with `err` on a compile or link error.
	inline gmlo::Linked* Compile(const std::string& source, std::string& err, const std::string& name = {})
	{
		auto* r = detail::Need(err);
		return r ? r->Compile(source.c_str(), name.c_str(), detail::ToString, &err) : nullptr;
	}

	// Links a prebuilt object (.gmlo text from GmlObjectCompiler) (game thread).
	inline gmlo::Linked* Load(const std::string& gmloText, std::string& err)
	{
		auto* r = detail::Need(err);
		return r ? r->Load(gmloText.c_str(), detail::ToString, &err) : nullptr;
	}

	// Runs linked code as `self`/`other` (game thread). `self` must be a real instance if the
	// code touches instance variables; null means the global instance. After a fault (err starts
	// with "exception") the VM state is not unwound: stop running linked code.
	inline bool Run(gmlo::Linked* code, CInstance* self, CInstance* other, RValue& result, std::string& err)
	{
		auto* r = detail::Need(err);
		return r && r->Run(code, self, other, &result, detail::ToString, &err);
	}

	// The single entry point: compile (cached), link (cached) and run `source` on this runner.
	inline bool CompileAndRun(const std::string& source, CInstance* self, RValue& result, std::string& err,
		CInstance* other = nullptr)
	{
		auto* r = detail::Need(err);
		return r && r->CompileAndRun(source.c_str(), self, other, &result, detail::ToString, &err);
	}

	// ---- 1.1: script bodies and live replacement (game thread) ------------------------------

	// Runs linked code as a function body with arguments (argument0.., argument_count). The
	// args array stays the caller's. `result` is freed first and gets the return value.
	inline bool RunScript(gmlo::Linked* code, CInstance* self, CInstance* other, int argc, RValue* args,
		RValue& result, std::string& err)
	{
		auto* r = detail::NeedLive(err);
		return r && r->RunScript(code, self, other, argc, args, &result, detail::ToString, &err);
	}

	// Makes `target` (a script, or a gml_* code entry such as an object event) run `code`
	// instead of its own code until RevertLive. Returns the replacement's id (> 0), or 0 with `err`.
	inline int ReplaceLive(const std::string& target, gmlo::Linked* code, std::string& err)
	{
		auto* r = detail::NeedLive(err);
		return r ? r->Replace(target.c_str(), code, detail::ToString, &err) : 0;
	}

	// Compile (cached) + ReplaceLive. Compile errors come back in `err`.
	inline int ApplyLive(const std::string& target, const std::string& source, std::string& err)
	{
		if (!detail::NeedLive(err)) return 0;
		gmlo::Linked* code = Compile(source, err);
		return code ? ReplaceLive(target, code, err) : 0;
	}

	// Undoes one ReplaceLive/ApplyLive: the target runs the next newer remaining replacement, or
	// its own code again, from its next call.
	inline bool RevertLive(int id, std::string& err)
	{
		auto* r = detail::NeedLive(err);
		return r && r->Revert(id, detail::ToString, &err);
	}

	// ---- 1.2: live decompilation (game thread) -------------------------------------------------

	// The code `target` (a script name or gml_* code entry) runs now, decompiled to GML. False with
	// `err` when it cannot be read safely or decompiled (see the top of this file).
	inline bool DecompileLive(const std::string& target, std::string& gml, std::string& err, DecompileInfo* info = nullptr)
	{
		auto* r = detail::Need(err);
		if (!r) return false;
		if (detail::C().minor < 2) { err = "the GmlRuntime owner (an older plugin loaded first) has no live decompiler (interface 1.2)"; return false; }
		std::string text;
		DecompileInfo local;
		const bool ok = r->Decompile(target.c_str(), detail::ToString, &text, info ? info : &local);
		(ok ? gml : err) = std::move(text);
		return ok;
	}

	inline LiveStats GetLiveStats()
	{
		LiveStats s;
		std::string err;
		if (auto* r = detail::NeedLive(err)) r->GetLiveStats(s);
		return s;
	}
}
