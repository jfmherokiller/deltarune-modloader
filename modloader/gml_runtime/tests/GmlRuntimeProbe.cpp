// GmlRuntimeProbe - test plugin for the shared GML runtime (gml_runtime.hpp, ROADMAP 46).
//
// A second user of the runtime next to RunnerCompiler: it calls gmlrt::Init like every user,
// so whichever of the two loads first creates the runtime (and hosts the CLR) and the other
// attaches. Same DLL for VM and YYC runners. On the game thread, once the compiler is up, it
//   - runs its own snippet (a global counter) kRuns times through gmlrt::CompileAndRun and checks
//     the results ("probe 1" .. "probe N"), and that the repeat runs hit the compile cache;
//   - compiles kSharedSource, which RunnerCompiler's link plan may run too (gmlrt_shared.gml):
//     if RunnerCompiler compiled it first, the probe gets the cached code (no new link);
//   - logs who owns the runtime and how many coreclr.dll / hostfxr.dll modules the process has.
// Logs to <game>\gmlrt_probe.log; "probe done" marks the end.
#include <gml_runtime.hpp>
#include <append_log.hpp>
#include <psapi.h>
#include <string>
using namespace Aurie;
using namespace YYTK;

namespace
{
	YYTKInterface* g_Yytk = nullptr;
	modloader::AppendLog g_Log;
	uint64_t g_Events = 0;
	int g_Runs = 0, g_Failures = 0;
	bool g_Done = false, g_Started = false;
	gmlo::Linked* g_First = nullptr;
	constexpr int kRuns = 3;
	constexpr const char* kSource =
		"if (!variable_global_exists(\"gmlrt_probe\")) global.gmlrt_probe = 0;\n"
		"global.gmlrt_probe += 1;\n"
		"return \"probe \" + string(global.gmlrt_probe);\n";
	constexpr const char* kSharedSource = "return 6 * 7;\n";   // = compiler/fixtures/runtime_gml/gmlrt_shared.gml

	std::string ModuleName(void* module)
	{
		char name[MAX_PATH]{};
		GetModuleFileNameA(static_cast<HMODULE>(module), name, MAX_PATH);
		const char* slash = strrchr(name, '\\');
		return slash ? slash + 1 : name;
	}

	void LogClrModules()
	{
		HMODULE mods[1024];
		DWORD needed = 0;
		int clr = 0, fxr = 0;
		if (K32EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &needed))
			for (DWORD i = 0; i < needed / sizeof(HMODULE) && i < 1024; i++)
			{
				wchar_t base[MAX_PATH]{};
				K32GetModuleBaseNameW(GetCurrentProcess(), mods[i], base, MAX_PATH);
				clr += _wcsicmp(base, L"coreclr.dll") == 0;
				fxr += _wcsicmp(base, L"hostfxr.dll") == 0;
			}
		g_Log.Write("process modules: %d coreclr.dll, %d hostfxr.dll", clr, fxr);
	}

	void LogStats(const char* when)
	{
		const gmlrt::Stats s = gmlrt::GetStats();
		g_Log.Write("stats %s: %s runner, compiler state %d, %zu linked objects, %zu cached sources, strings %u (runner %u), owner %s",
			when, s.yyc ? "YYC" : "VM", s.compilerState, s.linkedObjects, s.cachedSources, s.strings, s.runnerStrings,
			ModuleName(s.ownerModule).c_str());
	}

	void Step(CInstance* self, CInstance* other, CCode* code)
	{
		if (g_Done || ++g_Events < 300) return;   // let the game finish its first room
		if (!code || !code->m_Name || strncmp(code->m_Name, "gml_Object_", 11) != 0) return;
		const int state = gmlrt::CompilerState();
		if (state == gmlrt::CompilerStarting) return;
		std::string err;
		if (!g_Started)
		{
			g_Started = true;
			g_Log.Write("runtime %s; compiler: %s", gmlrt::OwnsRuntime() ? "created by this plugin" : "attached (another plugin created it)",
				gmlrt::CompilerInfo().c_str());
			LogStats("before");
			if (state != gmlrt::CompilerReady || !gmlrt::Ready(err))
			{
				g_Log.Write("FAIL: runtime not usable: %s", err.c_str());
				g_Done = true;
				return;
			}
			const size_t cachedBefore = gmlrt::GetStats().cachedSources;
			RValue shared;
			if (gmlrt::CompileAndRun(kSharedSource, nullptr, shared, err))
			{
				const bool hit = gmlrt::GetStats().cachedSources == cachedBefore;
				g_Log.Write("shared snippet -> %s (%s)", shared.ToString().c_str(),
					hit ? "compile cache hit: another plugin compiled it first" : "compiled here first");
				g_Failures += shared.ToDouble() != 42;
			}
			else { g_Log.Write("FAIL: shared snippet: %s", err.c_str()); g_Failures++; }
		}
		RValue result;
		gmlo::Linked* linked = gmlrt::Compile(kSource, err);
		if (g_Runs == 0) g_First = linked;
		else if (linked != g_First) { g_Log.Write("FAIL: run %d missed the compile cache", g_Runs + 1); g_Failures++; }
		if (!gmlrt::CompileAndRun(kSource, self, result, err, other))
		{
			g_Log.Write("FAIL: run %d: %s", g_Runs + 1, err.c_str());
			g_Failures++;
			g_Done = true;
			return;
		}
		const std::string want = "probe " + std::to_string(++g_Runs);
		const std::string got = result.ToString();
		g_Log.Write("run %d -> %s (%s)", g_Runs, got.c_str(), got == want ? "PASS" : "FAIL");
		g_Failures += got != want;
		if (g_Runs < kRuns) return;
		LogStats("after");
		LogClrModules();
		g_Log.Write("probe done: %d failure(s)", g_Failures);
		g_Done = true;
	}

	void CodeCallback(FWCodeEvent& event)
	{
		auto& [self, other, code, argc, args] = event.Arguments();
		Step(self, other, code);
	}
}

EXPORTED AurieStatus ModuleInitialize(IN AurieModule* Module, IN const fs::path& ModulePath)
{
	UNREFERENCED_PARAMETER(ModulePath);
	g_Yytk = GetInterface();
	if (!g_Yytk) return AURIE_MODULE_DEPENDENCY_NOT_RESOLVED;
	wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
	std::wstring dir(exe); dir = dir.substr(0, dir.find_last_of(L"\\") + 1);
	DeleteFileW((dir + L"gmlrt_probe.log").c_str());
	g_Log.Open((dir + L"gmlrt_probe.log").c_str(), "[GmlRuntimeProbe] ");
	const AurieStatus st = gmlrt::Init(Module, g_Yytk);
	g_Log.Write("gmlrt::Init: %s, %s", AurieStatusToString(st), gmlrt::OwnsRuntime() ? "created the runtime" : "attached");
	if (!AurieSuccess(st)) return st;
	return g_Yytk->CreateCallback(Module, EVENT_OBJECT_CALL, CodeCallback, 0);
}
