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
//               LooseModCompiler.RuntimeExports.CompileObject (Underanalyzer, the same code as the
//               GmlObjectCompiler CLI) in the .NET runtime shipped in <game>/mods/tools/compiler.
//               The data.win on disk is only the compile context (asset names, scripts, version).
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
// Threads: Compile/Load/Run/CompileAndRun/Ready on the game thread only (a YYTK callback; they
// touch the runner). Init, StartCompiler, CompilerState, CompileObject and ManagedFunction on any.
// Design and limits: compiler/RUNTIME_COMPILER.md, "Runtime GML API".
#pragma once
#include <gmlo_link.hpp>
#include <string>

namespace gmlrt
{
	using namespace YYTK;

	constexpr const char* InterfaceName = "GmlRuntime";
	constexpr short InterfaceMajor = 1, InterfaceMinor = 0;

	// LooseModCompiler.RuntimeExports.CompileObject: (data.win path, code name, gml, out, capacity) ->
	// .gmlo text length in bytes, or -(error length) - 1 with the error text in `out`. Thread-safe.
	using CompileObjectFn = int (*)(const char* dataPath, const char* codeName, const char* gml, char* out, int capacity);
	inline constexpr const char* kCompilerType = "LooseModCompiler.RuntimeExports, LooseModCompiler";
	inline constexpr const char* kCompileObject = "CompileObject";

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

	// The shared runtime. Plugins call it through the wrappers below.
	struct GmlRuntimeInterface : Aurie::AurieInterfaceBase
	{
		// False (with `err`) when this YYToolkit cannot run code objects. Creates the linker.
		virtual bool Ready(TextFn err, void* user) = 0;
		// Starts the CLR and loads the compile context on a worker thread; once per process.
		virtual void StartCompiler() = 0;
		virtual int CompilerState() = 0;
		// The compile-context result ("context VM"/"context YYC") or why the compiler failed.
		virtual void CompilerInfo(TextFn out, void* user) = 0;
		// The data.win used as compile context, and the compiler folder (UTF-8).
		virtual const char* DataWin() = 0;
		virtual const char* CompilerDir() = 0;
		// Another [UnmanagedCallersOnly] export of the hosted runtime ("Namespace.Type, Assembly").
		// Null until CompilerState() is CompilerReady.
		virtual void* ManagedFunction(const char* type, const char* method, TextFn err, void* user) = 0;
		// GML source -> .gmlo text (`out` gets the text on success, the error otherwise). Any thread.
		virtual bool CompileObject(const char* source, const char* name, TextFn out, void* user) = 0;
		// Compile + link, cached by (name, source). Empty name = gml_GlobalScript_gmlrt_<n>.
		virtual gmlo::Linked* Compile(const char* source, const char* name, TextFn err, void* user) = 0;
		// Links prebuilt .gmlo text (GmlObjectCompiler output); identical objects link once.
		virtual gmlo::Linked* Load(const char* gmloText, TextFn err, void* user) = 0;
		// Runs linked code as self/other; null self = the global instance, null other = self.
		virtual bool Run(gmlo::Linked* code, CInstance* self, CInstance* other, RValue* result, TextFn err, void* user) = 0;
		virtual bool CompileAndRun(const char* source, CInstance* self, CInstance* other, RValue* result, TextFn err, void* user) = 0;
		virtual void GetStats(Stats& out) = 0;
	};

	// Used only by the plugin that creates the runtime.
	struct Options
	{
		std::wstring compilerDir;   // default <exe folder>\mods\tools\compiler
		std::string dataWin;        // default: the -game argument, else data.win (cwd)
		bool startCompiler = true;  // call StartCompiler() (Load/Run of .gmlo need no CLR)
	};

	namespace detail
	{
		struct ClientState
		{
			GmlRuntimeInterface* shared = nullptr;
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
			}
			else if ((c.shared = detail::CreateOwner(module, yytk, options)))
				c.owner = true;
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
}
