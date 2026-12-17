// LiveReplaceProbe - test plugin for live replacement with linked code (gml_runtime.hpp 1.1,
// ROADMAP 42): gmlrt::ApplyLive / RevertLive on a script and on an object event, VM and YYC.
//
// After `start` object events it runs a fixed plan, one step per frame:
//   1. stacking: two live replacements of the script (and of the event), reverted newest-first
//      and oldest-first; the newest remaining one must run, then the game's own code;
//   2. `cycles` x (apply script, check, revert, check, apply event, check, revert, check):
//      - script: a native call (script_execute from C++) must return `script_expect` while
//        applied and the original value after revert; calls made by the game itself are
//        checked through `seen` (VM: a global the fixture sets from a bytecode call each frame)
//        or `natural_prefix` (a post-hook on the script: every value the game's callers got
//        while applied starts with it, none after the revert);
//      - event: the replacement increments global.lp_live_hits; the game's own event is seen
//        through `orig` (VM: a global the fixture's event increments) or, on YYC, a detour on
//        the event's compiled function that counts its calls;
//   3. memory: private bytes, linked objects and cached sources after cycle 10 and at the end
//      (re-applying the same source must reuse the linked code);
//   4. `final`: re-apply (script, event) and screen_save(live_probe.png) if screenshot=1 (ends
//      DELTARUNE under Proton, so it is the last step).
// Options: [demo] in <game>\live_probe.ini; defaults are per runner (VM: the LiveProbe loose mod
// on the DELTARUNE launcher; YYC: Dwarf Eats Mountain's loc and oGUI Step). Logs to
// <game>\live_probe.log; "probe done" marks the end.
#include <gml_runtime.hpp>
#include <script_hooks.hpp>
#include <append_log.hpp>
#include <psapi.h>
#include <functional>
#include <string>
#include <vector>
using namespace Aurie;
using namespace YYTK;

namespace
{
	YYTKInterface* g_Yytk = nullptr;
	AurieModule* g_Module = nullptr;
	modloader::AppendLog g_Log;
	std::wstring g_Ini;
	uint64_t g_Events = 0, g_Frames = 0, g_Start = 300;
	bool g_Installed = false, g_Done = false, g_Shot = false;
	int g_Failures = 0, g_Checks = 0;

	struct Config
	{
		std::string script, scriptArg, scriptSource, scriptSource2, scriptExpect, scriptExpect2;
		std::string seen, naturalPrefix;
		std::string event, eventSource, eventSource2, orig;
		int cycles = 100;
		std::string final;
	} C;

	std::string Option(const wchar_t* key, const std::string& fallback)
	{
		wchar_t buf[2048] = L"";
		GetPrivateProfileStringW(L"demo", key, L"\x01", buf, 2048, g_Ini.c_str());
		if (buf[0] == 1 && buf[1] == 0) return fallback;
		char out[4096] = "";
		WideCharToMultiByte(CP_UTF8, 0, buf, -1, out, sizeof(out), nullptr, nullptr);
		std::string s = out;
		for (size_t i = 0; (i = s.find("\\n", i)) != std::string::npos;) s.replace(i, 2, "\n");
		return s;
	}

	void Log(const char* fmt, ...)
	{
		char buf[4096];
		va_list va; va_start(va, fmt); vsnprintf(buf, sizeof(buf), fmt, va); va_end(va);
		g_Log.Write("%s", buf);
	}

	void Check(bool ok, const char* what, const std::string& detail = {})
	{
		g_Checks++;
		if (ok) return;
		if (++g_Failures <= 20) Log("FAIL: %s %s", what, detail.c_str());
	}

	RValue Arg(const std::string& s)
	{
		char* end = nullptr;
		double d = strtod(s.c_str(), &end);
		if (!s.empty() && end && !*end) return RValue(d);
		return RValue(std::string_view(s));
	}

	std::string Show(const RValue& v)
	{
		if (v.m_Kind == VALUE_UNDEFINED) return "undefined";
		if (v.m_Kind == VALUE_STRING) return v.ToString();
		if (v.m_Kind == VALUE_REAL || v.m_Kind == VALUE_INT32 || v.m_Kind == VALUE_INT64 || v.m_Kind == VALUE_BOOL)
		{
			char b[64];
			snprintf(b, sizeof(b), "%.15g", v.ToDouble());
			return b;
		}
		return v.GetKindName();
	}

	// --- observations ---------------------------------------------------------------------
	bool g_InNative = false;
	std::string Native()   // the script from C++: script_execute -> VM::Exec (VM) / the entry detour (YYC)
	{
		g_InNative = true;
		RValue index = g_Yytk->CallBuiltin("asset_get_index", { RValue(std::string_view(C.script)) });
		RValue v = g_Yytk->CallBuiltin("script_execute", { index, Arg(C.scriptArg) });
		g_InNative = false;
		return Show(v);
	}

	double Global(const std::string& name)
	{
		if (name.empty()) return 0;
		RValue v = g_Yytk->CallBuiltin("variable_global_get", { RValue(std::string_view(name)) });
		return v.m_Kind == VALUE_UNDEFINED ? 0 : v.ToDouble();
	}
	std::string GlobalText(const std::string& name)
	{
		return Show(g_Yytk->CallBuiltin("variable_global_get", { RValue(std::string_view(name)) }));
	}

	uint64_t g_NaturalLive = 0, g_NaturalOther = 0;
	void NaturalPost(const gm::ScriptCall&, RValue& result, void*)
	{
		if (g_InNative || C.naturalPrefix.empty()) return;
		std::string s = result.m_Kind == VALUE_STRING ? result.ToString() : Show(result);
		(s.rfind(C.naturalPrefix, 0) == 0 ? g_NaturalLive : g_NaturalOther)++;
	}

	// YYC: calls of the event's own compiled function.
	using PFN_Event = void* (*)(void*, void*, void*, void*);
	PFN_Event g_EventOriginal = nullptr;
	uint64_t g_EventOwnCalls = 0;
	void* EventDetour(void* a, void* b, void* c, void* d) { g_EventOwnCalls++; return g_EventOriginal(a, b, c, d); }

	double OrigCount() { return C.orig.empty() ? (double)g_EventOwnCalls : Global(C.orig); }

	// --- the plan ---------------------------------------------------------------------------
	std::vector<std::function<void()>> g_Steps;
	size_t g_Step = 0;
	std::string g_Original, g_OriginalSeen;
	double g_Live0 = 0, g_Orig0 = 0, g_Live20 = 0;
	int g_ScriptId = 0, g_EventId = 0;
	uint64_t g_NaturalLive0 = 0, g_NaturalOther0 = 0;
	struct Snapshot { size_t privateBytes = 0, linked = 0, sources = 0, entries = 0; uint64_t applied = 0, runs = 0; };
	Snapshot g_At10;

	Snapshot Take()
	{
		Snapshot s;
		// PagefileUsage: the process's committed private memory.
		PROCESS_MEMORY_COUNTERS pmc{};
		pmc.cb = sizeof(pmc);
		if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) s.privateBytes = pmc.PagefileUsage;
		gmlrt::Stats st = gmlrt::GetStats();
		gmlrt::LiveStats ls = gmlrt::GetLiveStats();
		s.linked = st.linkedObjects;
		s.sources = st.cachedSources;
		s.entries = ls.activeScripts + ls.activeCode;
		s.applied = ls.applied;
		s.runs = ls.scriptRuns;
		return s;
	}

	int Apply(const std::string& target, const std::string& source)
	{
		std::string err;
		int id = gmlrt::ApplyLive(target, source, err);
		Check(id > 0, "apply", target + ": " + err);
		return id;
	}
	void Revert(int& id)
	{
		std::string err;
		Check(id > 0 && gmlrt::RevertLive(id, err), "revert", err);
		id = 0;
	}
	void ExpectNative(const std::string& want, const char* when)
	{
		std::string got = Native();
		Check(got == want, when, "native " + C.script + "(" + C.scriptArg + ") = " + got + ", want " + want);
	}
	void MarkNatural() { g_NaturalLive0 = g_NaturalLive; g_NaturalOther0 = g_NaturalOther; }
	void ExpectGameSaw(bool live, const char* when)
	{
		if (!C.seen.empty())
		{
			std::string got = GlobalText(C.seen), want = live ? C.scriptExpect : g_OriginalSeen;
			Check(got == want, when, "global." + C.seen + " = " + got + ", want " + want);
		}
		if (!C.naturalPrefix.empty())
		{
			uint64_t l = g_NaturalLive - g_NaturalLive0, o = g_NaturalOther - g_NaturalOther0;
			Check(live ? (l > 0 && o == 0) : (o > 0 && l == 0), when,
				"game's calls: " + std::to_string(l) + " live, " + std::to_string(o) + " other");
		}
	}
	void MarkEvent() { g_Live0 = Global("lp_live_hits"); g_Live20 = Global("lp_live_hits2"); g_Orig0 = OrigCount(); }
	// which: 0 = the game's own event ran, 1 = source 1, 2 = source 2 (and nothing else)
	void ExpectEvent(int which, const char* when)
	{
		double l1 = Global("lp_live_hits") - g_Live0, l2 = Global("lp_live_hits2") - g_Live20, o = OrigCount() - g_Orig0;
		bool ok = which == 0 ? (o > 0 && l1 == 0 && l2 == 0) : which == 1 ? (l1 > 0 && o == 0 && l2 == 0) : (l2 > 0 && o == 0 && l1 == 0);
		char b[160];
		snprintf(b, sizeof(b), "event runs since last step: own %g, live %g, live2 %g (want %s)", o, l1, l2,
			which == 0 ? "own" : which == 1 ? "live" : "live2");
		Check(ok, when, b);
	}

	void BuildPlan()
	{
		auto& s = g_Steps;
		if (Option(L"control", "0") == "1")
		{
			// Same number of frames with no replacement: the game's own memory growth.
			for (int i = 0; i < 7 + 5 * C.cycles; i++)
				s.push_back([i] {
					if (i == 7 + 5 * 10) g_At10 = Take();
					if (i == 6 + 5 * C.cycles)
						Log("control (no replacement), frames of cycles 10..%d: private bytes %+lld KB; probe done", C.cycles,
							((long long)Take().privateBytes - (long long)g_At10.privateBytes) / 1024);
				});
			return;
		}
		// 1. stacking, scripts (all in one frame: native calls see the change at once)
		s.push_back([] {
			g_Original = Native();
			if (!C.seen.empty()) g_OriginalSeen = GlobalText(C.seen);
			Log("%s(%s) = %s before any replacement; game saw %s", C.script.c_str(), C.scriptArg.c_str(), g_Original.c_str(),
				C.seen.empty() ? "(post-hook check)" : g_OriginalSeen.c_str());
			int a = Apply(C.script, C.scriptSource);
			ExpectNative(C.scriptExpect, "stack: first applied");
			int b = Apply(C.script, C.scriptSource2);
			ExpectNative(C.scriptExpect2, "stack: second applied (newest runs)");
			Revert(b);
			ExpectNative(C.scriptExpect, "stack: newest reverted");
			Revert(a);
			ExpectNative(g_Original, "stack: all reverted");
			a = Apply(C.script, C.scriptSource);
			b = Apply(C.script, C.scriptSource2);
			Revert(a);
			ExpectNative(C.scriptExpect2, "stack: older reverted (newest still runs)");
			Revert(b);
			ExpectNative(g_Original, "stack: all reverted again");
			Log("script stacking checked");
		});
		// 1b. stacking, events (one frame per state)
		static int e1 = 0, e2 = 0;
		s.push_back([] { MarkEvent(); e1 = Apply(C.event, C.eventSource); });
		s.push_back([] { ExpectEvent(1, "event stack: first applied"); MarkEvent(); e2 = Apply(C.event, C.eventSource2); });
		s.push_back([] { ExpectEvent(2, "event stack: second applied"); MarkEvent(); Revert(e2); });
		s.push_back([] { ExpectEvent(1, "event stack: newest reverted"); MarkEvent(); e2 = Apply(C.event, C.eventSource2); Revert(e1); });
		s.push_back([] { ExpectEvent(2, "event stack: older reverted"); MarkEvent(); Revert(e2); });
		s.push_back([] { ExpectEvent(0, "event stack: all reverted"); Log("event stacking checked"); });
		// 2. cycles
		for (int i = 1; i <= C.cycles; i++)
		{
			s.push_back([] { MarkNatural(); g_ScriptId = Apply(C.script, C.scriptSource); ExpectNative(C.scriptExpect, "cycle: applied"); });
			s.push_back([] {
				ExpectGameSaw(true, "cycle: game's calls while applied");
				Revert(g_ScriptId);
				ExpectNative(g_Original, "cycle: reverted");
				MarkNatural();
			});
			s.push_back([] { ExpectGameSaw(false, "cycle: game's calls after revert"); MarkEvent(); g_EventId = Apply(C.event, C.eventSource); });
			s.push_back([] { ExpectEvent(1, "cycle: event applied"); MarkEvent(); Revert(g_EventId); });
			s.push_back([i] {
				ExpectEvent(0, "cycle: event reverted");
				if (i == 1 || i % 25 == 0)
				{
					Snapshot n = Take();
					Log("cycle %d: %d checks, %d failures; private %zu KB, %zu linked objects, %zu cached sources, %llu applied, %llu script runs",
						i, g_Checks, g_Failures, n.privateBytes / 1024, n.linked, n.sources, (unsigned long long)n.applied,
						(unsigned long long)n.runs);
				}
				if (i == 10) g_At10 = Take();
			});
		}
		// 3. memory and state
		s.push_back([] {
			Snapshot n = Take();
			const long long dkb = ((long long)n.privateBytes - (long long)g_At10.privateBytes) / 1024;
			Log("cycles 10..%d: private bytes %+lld KB, linked objects %zu -> %zu, cached sources %zu -> %zu, live entries now %zu",
				C.cycles, dkb, g_At10.linked, n.linked, g_At10.sources, n.sources, n.entries);
			Check(n.linked == g_At10.linked && n.sources == g_At10.sources, "re-applying the same source reused the linked code");
			Check(n.entries == 0, "nothing left applied");
			gmlrt::LiveStats ls = gmlrt::GetLiveStats();
			Log("live stats: %llu applied, %llu reverted, %llu script runs, %zu patched code entries, CCode list %zu entries",
				(unsigned long long)ls.applied, (unsigned long long)ls.reverted, (unsigned long long)ls.scriptRuns, ls.patchedCode, ls.codeEntries);
			Check(ls.patchedCode == 0, "no code entry left patched");
			if (gm::GetRunner() == gm::Runner::VM && gm::OwnsHooks())
			{
				auto rs = yyc::vm::GetReplaceStats();
				auto rt = yyc::vm::GetReturnStats();
				Log("GmScriptHooks: %llu bytecode + %llu native replaced calls, %llu declined, %llu orphan stubs; %zu pending, %llu stale",
					(unsigned long long)rs.bytecode, (unsigned long long)rs.native, (unsigned long long)rs.declined,
					(unsigned long long)rs.orphans, rt.pending, (unsigned long long)rt.stale);
				Check(rs.orphans == 0 && rt.stale == 0, "no orphan stubs / stale frame records");
			}
			Log("probe done: %d checks, %d failure(s)", g_Checks, g_Failures);
		});
		// 4. final state for a screenshot
		s.push_back([] {
			if (C.final.find("script") != std::string::npos) g_ScriptId = Apply(C.script, C.scriptSource);
			if (C.final.find("event") != std::string::npos) g_EventId = Apply(C.event, C.eventSource);
		});
		s.push_back([] {});
		s.push_back([] {
			Log("final: %s(%s) = %s", C.script.c_str(), C.scriptArg.c_str(), Native().c_str());
			if (Option(L"screenshot", "0") == "1")
			{
				Log("screen_save(live_probe.png); the game may end here");
				g_Yytk->CallBuiltin("screen_save", { RValue("live_probe.png") });
			}
			if (g_ScriptId) Revert(g_ScriptId);
			if (g_EventId) Revert(g_EventId);
			Log("final state reverted");
		});
	}

	void Install()
	{
		const bool yyc = gmlrt::IsYYC();
		AurieStatus st = gm::Init(g_Module, g_Yytk);
		Log("gm::Init: %s (%s); gmlrt %s; compiler: %s", AurieStatusToString(st), yyc ? "YYC" : "VM",
			gmlrt::OwnsRuntime() ? "created here" : "attached", gmlrt::CompilerInfo().c_str());
		C.script = Option(L"script", yyc ? "loc" : "lp_value");
		C.scriptArg = Option(L"script_arg", yyc ? "probe" : "3");
		C.scriptSource = Option(L"script_source", yyc ? "return \"LIVE \" + string(argument0);" : "return argument0 * 10;");
		C.scriptSource2 = Option(L"script_source2", yyc ? "return \"LIVE2 \" + string(argument0);" : "return argument0 * 100;");
		C.scriptExpect = Option(L"script_expect", yyc ? "LIVE probe" : "30");
		C.scriptExpect2 = Option(L"script_expect2", yyc ? "LIVE2 probe" : "300");
		C.seen = Option(L"seen", yyc ? "" : "lp_seen");
		C.naturalPrefix = Option(L"natural_prefix", yyc ? "LIVE " : "");
		C.event = Option(L"event", yyc ? "gml_Object_oGUI_Step_0" : "gml_Object_obj_ui_version_Draw_0");
		const std::string counter =
			"if (!variable_global_exists(\"lp_live_hits\")) global.lp_live_hits = 0;\nglobal.lp_live_hits += 1;\n";
		C.eventSource = Option(L"event_source", counter + (yyc
			? "global.lp_priests = getPriestCount();\n"
			: "var _v = global.lp_value(3);\ndraw_set_color(c_lime);\n"
			  "draw_text(x + 16, y + 4, \"LIVE event: lp_value(3) = \" + string(_v));\ndraw_set_color(c_white);\n"));
		C.eventSource2 = Option(L"event_source2",
			"if (!variable_global_exists(\"lp_live_hits2\")) global.lp_live_hits2 = 0;\nglobal.lp_live_hits2 += 1;\n");
		C.orig = Option(L"orig", yyc ? "" : "lp_draw_orig");
		C.cycles = atoi(Option(L"cycles", "100").c_str());
		C.final = Option(L"final", yyc ? "script" : "script,event");
		if (!AurieSuccess(st)) { g_Done = true; return; }
		if (!C.naturalPrefix.empty())
			Log("post-hook %s: %s", C.script.c_str(), AurieStatusToString(gm::AddPostHook(C.script, NaturalPost)));
		if (C.orig.empty())
			Log("own-call counter on %s: %s", C.event.c_str(),
				AurieStatusToString(yyc::Hook(g_Module, C.event, &EventDetour, &g_EventOriginal)));
		BuildPlan();
		Log("plan: %zu steps (%d cycles)", g_Steps.size(), C.cycles);
	}

	void FrameCallback(FWFrame&)
	{
		if (!g_Installed || g_Done) return;
		g_Frames++;
		if (g_Step >= g_Steps.size()) { g_Done = true; return; }
		g_Steps[g_Step++]();
	}

	void CodeCallback(FWCodeEvent&)
	{
		if (g_Installed || g_Done || ++g_Events < g_Start) return;
		const int state = gmlrt::CompilerState();
		if (state == gmlrt::CompilerStarting || state == gmlrt::CompilerNotStarted) return;
		std::string err;
		if (state != gmlrt::CompilerReady || !gmlrt::Ready(err))
		{
			Log("FAIL: runtime not usable: %s %s", err.c_str(), gmlrt::CompilerInfo().c_str());
			g_Done = true;
			return;
		}
		g_Installed = true;
		Install();
	}
}

EXPORTED AurieStatus ModuleInitialize(IN AurieModule* Module, IN const fs::path& ModulePath)
{
	UNREFERENCED_PARAMETER(ModulePath);
	g_Module = Module;
	g_Yytk = GetInterface();
	if (!g_Yytk) return AURIE_MODULE_DEPENDENCY_NOT_RESOLVED;
	wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
	std::wstring dir(exe); dir = dir.substr(0, dir.find_last_of(L"\\") + 1);
	g_Ini = dir + L"live_probe.ini";
	DeleteFileW((dir + L"live_probe.log").c_str());
	g_Log.Open((dir + L"live_probe.log").c_str(), "[LiveReplaceProbe] ");
	g_Start = strtoull(Option(L"start", "300").c_str(), nullptr, 10);
	const AurieStatus st = gmlrt::Init(Module, g_Yytk);
	Log("gmlrt::Init: %s, %s", AurieStatusToString(st), gmlrt::OwnsRuntime() ? "created the runtime" : "attached");
	if (!AurieSuccess(st)) return st;
	g_Yytk->CreateCallback(Module, EVENT_FRAME, FrameCallback, 0);
	return g_Yytk->CreateCallback(Module, EVENT_OBJECT_CALL, CodeCallback, 0);
}
