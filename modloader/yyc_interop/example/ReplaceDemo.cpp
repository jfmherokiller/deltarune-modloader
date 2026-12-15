// ReplaceDemo - test mod for gm::Replace (script_hooks.hpp): C++ implementations that run
// instead of a GML script's body. Same DLL for VM and YYC runners.
//
// Options, [demo] in <game>\replace_demo.ini (all optional):
//   version=<script>   replaced with ReplaceWith (std::function): returns "<original> C++"
//                      ("v23 C++" for DELTARUNE's get_version, which the launcher's version
//                      label draws). A post-hook on it logs what callers receive.
//   chain=<script>     two replacements (ReplaceProbe's rp_double): an older one that returns
//                      arg0 * 2 like the body and declines every 4th call (the body runs),
//                      and a newer one that always declines (logs the multi-mod warning,
//                      checks the newest-first order). An observer checks that pre-hooks fire
//                      before the replacements.
//   add=<script>       replaced: returns arg0 + arg1 + 1 (the ReplaceProbe loose mod's rp_add;
//                      its rp_sum(n) recurses through it, so rp_sum(10) becomes 65)
//   triple=<text>      every script whose name contains <text>: returns arg0 * 3 + 0.5
//                      (ReplaceProbe's struct method rp_obj.triple)
//   decline=<script>   a replacement that declines every call plus a post-hook: the body
//                      runs as before (any game; used on YYC with Dwarf Eats Mountain's loc)
//   constant=<script>=<number>  replaced with a constant number
//   stress=<n>         at frame 300: n native calls of `version` (script_execute from C++), checked
//   unreplace=<frame>  at that frame: remove the `version` and `add` replacements and check
//                      that the bodies run again; 60 frames later put them back
//   frames=<n>         report after n frames (default 900)
//   screenshot=1       screen_save(replace_demo.png) after the report (ends DELTARUNE under
//                      Proton, so it is the last step)
// Logs to <game>\replace_demo.log; "demo done" marks the end.
#include <script_hooks.hpp>
#include <append_log.hpp>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <set>
#include <string>
#include <vector>
using namespace Aurie;
using namespace YYTK;

static YYTKInterface* g_Yytk = nullptr;
static AurieModule* g_Module = nullptr;
static modloader::AppendLog g_Log;
static std::wstring g_Ini;
static uint64_t g_Frames = 0, g_ReportAt = 900, g_UnreplaceAt = 0;
static bool g_Installed = false, g_Reported = false, g_Finished = false;

static std::string Option(const wchar_t* key)
{
	wchar_t buf[512] = L"";
	GetPrivateProfileStringW(L"demo", key, L"", buf, 512, g_Ini.c_str());
	char out[512] = "";
	WideCharToMultiByte(CP_UTF8, 0, buf, -1, out, sizeof(out), nullptr, nullptr);
	return out;
}

static void Log(const char* fmt, ...)
{
	char buf[2048];
	va_list va; va_start(va, fmt); vsnprintf(buf, sizeof(buf), fmt, va); va_end(va);
	g_Log.Write("%s", buf);
}

static std::string Show(const RValue& v)
{
	if (v.m_Kind == VALUE_UNDEFINED)
		return "undefined";
	if (v.m_Kind == VALUE_REAL || v.m_Kind == VALUE_INT32 || v.m_Kind == VALUE_INT64 || v.m_Kind == VALUE_BOOL)
	{
		char b[64];
		snprintf(b, sizeof(b), "%g", v.ToDouble());
		return b;
	}
	if (v.m_Kind == VALUE_STRING)
		return "\"" + v.ToString() + "\"";
	return v.GetKindName();
}

static double Num(const gm::ScriptCall& call, int i)
{
	RValue* a = call.Arg(i);
	return a && a->m_Kind != VALUE_UNDEFINED ? a->ToDouble() : 0;
}

// Stack use seen by replacements, per (script, depth): constant if calls leave no drift.
struct StackTrack
{
	int first = -1, last = -1, lo = 1 << 30, hi = -1;
	uint64_t samples = 0;
	std::set<int> distinct;
	void Add(void* vm)
	{
		if (!vm)
			return;
		int v = yyc::vm::StackInUse(vm);
		if (first < 0)
			first = v;
		last = v;
		lo = (std::min)(lo, v);
		hi = (std::max)(hi, v);
		samples++;
		if (distinct.size() < 64)
			distinct.insert(v);
	}
	void Report(const char* what) const
	{
		if (!samples)
		{
			Log("  %s: no bytecode calls sampled", what);
			return;
		}
		Log("  %s: VM stack in use over %llu bytecode calls: first %d, last %d, min %d, max %d, %zu distinct -> %s",
			what, (unsigned long long)samples, first, last, lo, hi, distinct.size(),
			first == last ? "no drift" : "CHECK");
	}
};

// --- version: ReplaceWith (std::function), post-hook on the replaced script -------------
static std::string g_Version, g_VersionOriginal;
static gm::ReplaceHandle* g_VersionHandle = nullptr;
static uint64_t g_VersionCalls = 0, g_VersionPost = 0;
static StackTrack g_VersionStack;

static RValue VersionReplacement(const gm::ScriptCall& call)
{
	g_VersionCalls++;
	g_VersionStack.Add(call.vm);
	if (g_VersionCalls <= 3)
		Log("version replacement: call %llu, argc %d, depth %d, from %s", (unsigned long long)g_VersionCalls,
			call.argc, call.depth, call.vm ? "bytecode" : "native code");
	return RValue(std::string_view(g_VersionOriginal + " C++"));
}

static void VersionPost(const gm::ScriptCall& call, RValue& result, void*)
{
	if (++g_VersionPost <= 3)
		Log("version post-hook: %s returned %s (depth %d)", call.name, Show(result).c_str(), call.depth);
}

static bool ReplaceVersion()
{
	AurieStatus st = AURIE_SUCCESS;
	g_VersionHandle = gm::ReplaceWith(g_Version, VersionReplacement, &st);
	Log("replace %s: %s", g_Version.c_str(), AurieStatusToString(st));
	return g_VersionHandle != nullptr;
}

// --- chain: two replacements (newest first, decline to the body) plus an observer -----------
static std::string g_Chain;
static uint64_t g_Seq = 0, g_LastObserved = 0, g_LastNewer = 0;
static uint64_t g_ChainObserved = 0, g_NewerRuns = 0, g_OlderRuns = 0, g_OlderDeclined = 0,
	g_OrderErrors = 0;
static StackTrack g_ChainStack;

static void ChainObserver(const gm::CallInfo&, void*)
{
	g_ChainObserved++;
	g_LastObserved = ++g_Seq;
}

static bool ChainNewer(const gm::ScriptCall& call, RValue&, void*)
{
	g_NewerRuns++;
	g_LastNewer = ++g_Seq;
	if (g_LastObserved != g_LastNewer - 1)
		g_OrderErrors++;   // the observer did not run right before
	g_ChainStack.Add(call.vm);
	return false;
}

static bool ChainOlder(const gm::ScriptCall& call, RValue& result, void*)
{
	uint64_t seq = ++g_Seq;
	if (g_LastNewer != seq - 1)
		g_OrderErrors++;   // the newer replacement did not run right before
	if (++g_OlderRuns % 4 == 0)
	{
		g_OlderDeclined++;
		return false;      // the GML body runs
	}
	result = RValue(Num(call, 0) * 2);   // what the body (rp_double) returns
	return true;
}

// --- add / triple: arguments, recursion through a replaced script, struct methods ----------
static std::string g_Add;
static std::vector<std::string> g_Triples;
static uint64_t g_AddCalls = 0, g_TripleCalls = 0, g_SumPost = 0;
static StackTrack g_AddStack;
static int g_AddMaxDepth = 0;

static bool AddReplacement(const gm::ScriptCall& call, RValue& result, void*)
{
	g_AddCalls++;
	g_AddMaxDepth = (std::max)(g_AddMaxDepth, call.depth);
	if (call.depth == 2)   // rp_sum(1) -> rp_add: one fixed call site and depth
		g_AddStack.Add(call.vm);
	result = RValue(Num(call, 0) + Num(call, 1) + 1);
	return true;
}

static uint64_t g_TripleSelfOk = 0;
static bool TripleReplacement(const gm::ScriptCall& call, RValue& result, void*)
{
	g_TripleCalls++;
	// A method call runs with its bound self: global.rp_obj, which has rp_tag = 7.
	RValue self(call.self);
	RValue* tag = call.self ? self.GetRefMember("rp_tag") : nullptr;
	if (tag && tag->m_Kind != VALUE_UNDEFINED && tag->ToDouble() == 7)
		g_TripleSelfOk++;
	result = RValue(Num(call, 0) * 3 + 0.5);
	return true;
}

static void SumPost(const gm::ScriptCall& call, RValue& result, void*)
{
	if (call.depth == 1 && ++g_SumPost <= 3)
		Log("rp_sum(%s) returned %s (65 with rp_add replaced, 55 without)",
			call.Arg(0) ? Show(*call.Arg(0)).c_str() : "?", Show(result).c_str());
}

// --- decline / constant: simple forms for any game (used on YYC) -------------------------
static std::string g_Decline, g_Constant;
static double g_ConstantValue = 0;
static uint64_t g_DeclineRuns = 0, g_DeclinePost = 0, g_ConstantRuns = 0;

static bool DeclineAll(const gm::ScriptCall&, RValue&, void*)
{
	g_DeclineRuns++;
	return false;
}
static void DeclinePost(const gm::ScriptCall& call, RValue& result, void*)
{
	if (++g_DeclinePost <= 3)
		Log("decline: %s ran its body and returned %s", call.name, Show(result).c_str());
}
static bool ConstantReplacement(const gm::ScriptCall&, RValue& result, void*)
{
	g_ConstantRuns++;
	result = RValue(g_ConstantValue);
	return true;
}

// --- native stress / unreplace ---------------------------------------------------------------
// A call from native code: the built-in script_execute (on VM it enters the interpreter
// through VM::Exec). YYToolkit's CallGameScript calls m_Functions->m_ScriptFunction, which
// only exists on YYC.
static RValue NativeCall(const std::string& name)
{
	RValue index = g_Yytk->CallBuiltin("asset_get_index", { RValue(std::string_view(name)) });
	return g_Yytk->CallBuiltin("script_execute", { index });
}

static void NativeStress(int n)
{
	std::string want = g_VersionOriginal + " C++";
	uint64_t bad = 0;
	LARGE_INTEGER f, t0, t1;
	QueryPerformanceFrequency(&f);
	QueryPerformanceCounter(&t0);
	for (int i = 0; i < n; i++)
	{
		RValue v = NativeCall(g_Version);
		if (v.m_Kind != VALUE_STRING || v.ToString() != want)
			if (++bad <= 3)
				Log("MISMATCH native call %d: %s", i, Show(v).c_str());
	}
	QueryPerformanceCounter(&t1);
	Log("stress: %d native calls of %s in %.1f ms, %llu mismatches", n, g_Version.c_str(),
		(t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart, (unsigned long long)bad);
}

static void Unreplace()
{
	if (g_VersionHandle)
	{
		Log("unreplace %s: %s", g_Version.c_str(), AurieStatusToString(gm::Unreplace(g_VersionHandle)));
		RValue v = NativeCall(g_Version);
		Log("  %s() after unreplace = %s (want \"%s\")", g_Version.c_str(), Show(v).c_str(), g_VersionOriginal.c_str());
	}
	if (!g_Add.empty())
		Log("unreplace %s: %s", g_Add.c_str(), AurieStatusToString(gm::Unreplace(g_Add, AddReplacement)));
}

static void Rereplace()
{
	if (!g_Version.empty() && ReplaceVersion())
	{
		RValue v = NativeCall(g_Version);
		Log("  %s() after replace again = %s", g_Version.c_str(), Show(v).c_str());
	}
	if (!g_Add.empty())
		Log("replace %s again: %s", g_Add.c_str(), AurieStatusToString(gm::Replace(g_Add, AddReplacement)));
}

static std::vector<std::string> ScriptsContaining(const std::string& text)
{
	std::vector<std::string> out;
	if (gm::GetRunner() == gm::Runner::VM)
		yyc::vm::ForEach([&](const std::string& name, CScript*) {
			if (name.find(text) != std::string::npos)
				out.push_back(name);
		});
	else if (yyc::Functions().Find(text))
		out.push_back(text);
	return out;
}

static void Install()
{
	AurieStatus s = gm::Init(g_Module, g_Yytk);
	gm::Runner r = gm::GetRunner();
	Log("gm::Init: %s, runner %s, owns hooks: %d", AurieStatusToString(s),
		r == gm::Runner::VM ? "VM" : r == gm::Runner::YYC ? "YYC" : "unknown", gm::OwnsHooks());
	if (!AurieSuccess(s))
		return;

	g_Version = Option(L"version");
	if (!g_Version.empty())
	{
		// The body's own value, before the replacement is installed.
		g_VersionOriginal = NativeCall(g_Version).ToString();
		Log("%s() = \"%s\" before the replacement", g_Version.c_str(), g_VersionOriginal.c_str());
		ReplaceVersion();
		Log("post-hook %s: %s", g_Version.c_str(), AurieStatusToString(gm::AddPostHook(g_Version, VersionPost)));
	}
	if (r == gm::Runner::VM && gm::OwnsHooks())
	{
		auto base = (uintptr_t)GetModuleHandleW(nullptr);
		Log("VM::Exec at exe+0x%llx, ret exe+0x%llx",
			(unsigned long long)((uintptr_t)yyc::vm::ExecAddress() - base),
			(unsigned long long)((uintptr_t)yyc::vm::RetHandlerAddress() - base));
	}

	g_Chain = Option(L"chain");
	if (!g_Chain.empty())
	{
		// Separate statements: the registration order is what is being tested.
		AurieStatus observe = gm::Observe(g_Chain, ChainObserver);
		AurieStatus older = gm::Replace(g_Chain, ChainOlder);
		AurieStatus newer = gm::Replace(g_Chain, ChainNewer);
		Log("chain %s: observe %s, older %s, newer (always declines; expect a warning) %s", g_Chain.c_str(),
			AurieStatusToString(observe), AurieStatusToString(older), AurieStatusToString(newer));
	}

	g_Decline = Option(L"decline");
	if (!g_Decline.empty())
	{
		AurieStatus r1 = gm::Replace(g_Decline, DeclineAll);
		AurieStatus r2 = gm::AddPostHook(g_Decline, DeclinePost);
		Log("decline %s: replace %s, post-hook %s", g_Decline.c_str(), AurieStatusToString(r1), AurieStatusToString(r2));
	}
	std::string constant = Option(L"constant");
	size_t eq = constant.find('=');
	if (eq != std::string::npos)
	{
		g_Constant = constant.substr(0, eq);
		g_ConstantValue = strtod(constant.c_str() + eq + 1, nullptr);
		Log("constant %s = %g: %s", g_Constant.c_str(), g_ConstantValue,
			AurieStatusToString(gm::Replace(g_Constant, ConstantReplacement)));
		RValue v = NativeCall(g_Constant);
		Log("  %s() from C++ (script_execute) = %s", g_Constant.c_str(), Show(v).c_str());
	}

	g_Add = Option(L"add");
	if (!g_Add.empty())
	{
		Log("replace %s: %s", g_Add.c_str(), AurieStatusToString(gm::Replace(g_Add, AddReplacement)));
		Log("post-hook rp_sum: %s", AurieStatusToString(gm::AddPostHook("rp_sum", SumPost)));
	}
	std::string triple = Option(L"triple");
	if (!triple.empty())
		for (const std::string& name : ScriptsContaining(triple))
		{
			g_Triples.push_back(name);
			Log("replace %s: %s", name.c_str(), AurieStatusToString(gm::Replace(name, TripleReplacement)));
		}
}

static void Report()
{
	Log("report after %llu frames:", (unsigned long long)g_Frames);
	Log("  %s replacement ran %llu times, its post-hook %llu times", g_Version.c_str(),
		(unsigned long long)g_VersionCalls, (unsigned long long)g_VersionPost);
	g_VersionStack.Report(g_Version.c_str());
	Log("  chain %s: %llu observed, newer ran %llu, older ran %llu (declined %llu to the body), %llu order errors",
		g_Chain.c_str(), (unsigned long long)g_ChainObserved, (unsigned long long)g_NewerRuns,
		(unsigned long long)g_OlderRuns, (unsigned long long)g_OlderDeclined, (unsigned long long)g_OrderErrors);
	g_ChainStack.Report(g_Chain.c_str());
	Log("  %s replacement ran %llu times (max depth %d); triple (%zu scripts) ran %llu times, %llu with the bound self",
		g_Add.c_str(), (unsigned long long)g_AddCalls, g_AddMaxDepth, g_Triples.size(),
		(unsigned long long)g_TripleCalls, (unsigned long long)g_TripleSelfOk);
	g_AddStack.Report("rp_add from rp_sum(1)");
	if (!g_Decline.empty())
		Log("  decline %s: replacement ran %llu times, post-hook %llu times (equal: every call declined to the body)",
			g_Decline.c_str(), (unsigned long long)g_DeclineRuns, (unsigned long long)g_DeclinePost);
	if (!g_Constant.empty())
		Log("  constant %s: replacement ran %llu times", g_Constant.c_str(), (unsigned long long)g_ConstantRuns);
	if (gm::GetRunner() == gm::Runner::VM && gm::OwnsHooks())
	{
		auto rs = yyc::vm::GetReplaceStats();
		auto st = yyc::vm::GetReturnStats();
		Log("  replace stats: %llu from bytecode, %llu from native code, %llu declined to the body, %llu orphan stubs",
			(unsigned long long)rs.bytecode, (unsigned long long)rs.native, (unsigned long long)rs.declined,
			(unsigned long long)rs.orphans);
		Log("  return path: %zu pending, %llu paired, %llu dropped by VM_PopFrame, %llu stale",
			st.pending, (unsigned long long)st.paired, (unsigned long long)st.dropped, (unsigned long long)st.stale);
	}
}

// Runs in an object event, i.e. in the game's step.
static void CodeCallback(FWCodeEvent&)
{
	if (!g_Installed)
	{
		g_Installed = true;
		Install();
	}
	if (!g_Reported || g_Finished)
		return;
	g_Finished = true;
	if (Option(L"screenshot") == "1")
	{
		Log("screen_save(replace_demo.png); the game may end here");
		RValue saved = g_Yytk->CallBuiltin("screen_save", { RValue("replace_demo.png") });
		Log("screen_save -> %s", saved.ToString().c_str());
	}
	Log("demo done");
}

static void FrameCallback(FWFrame&)
{
	if (!g_Installed)
		return;
	g_Frames++;
	if (g_Frames == 300 && !g_Version.empty())
	{
		int n = atoi(Option(L"stress").c_str());
		if (n > 0)
			NativeStress(n);
	}
	if (g_UnreplaceAt && g_Frames == g_UnreplaceAt)
		Unreplace();
	if (g_UnreplaceAt && g_Frames == g_UnreplaceAt + 60)
		Rereplace();
	if (g_Frames == g_ReportAt && !g_Reported)
	{
		g_Reported = true;
		Report();
	}
}

EXPORTED AurieStatus ModuleInitialize(IN AurieModule* Module, IN const fs::path& ModulePath)
{
	UNREFERENCED_PARAMETER(ModulePath);
	g_Module = Module;
	g_Yytk = GetInterface();
	if (!g_Yytk)
		return AURIE_MODULE_DEPENDENCY_NOT_RESOLVED;
	wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
	std::wstring dir(exe); dir = dir.substr(0, dir.find_last_of(L"\\") + 1);
	g_Ini = dir + L"replace_demo.ini";
	DeleteFileW((dir + L"replace_demo.log").c_str());
	g_Log.Open((dir + L"replace_demo.log").c_str(), "[ReplaceDemo] ");
	std::string frames = Option(L"frames");
	if (!frames.empty())
		g_ReportAt = strtoull(frames.c_str(), nullptr, 10);
	g_UnreplaceAt = strtoull(Option(L"unreplace").c_str(), nullptr, 10);
	Log("ReplaceDemo start");
	g_Yytk->CreateCallback(Module, EVENT_FRAME, FrameCallback, 0);
	g_Yytk->CreateCallback(Module, EVENT_OBJECT_CALL, CodeCallback, 0);
	return AURIE_SUCCESS;
}
