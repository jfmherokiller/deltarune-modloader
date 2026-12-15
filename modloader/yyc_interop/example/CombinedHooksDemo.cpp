// CombinedHooksDemo - test mod for all three script_hooks.hpp mechanisms working together on
// DELTARUNE's own scripts during normal play: observers (pre), native replacement, post-hooks.
// Same DLL for VM and YYC runners; the checks below are written for DELTARUNE (VM).
//
// What it registers (options in [demo] of <game>\combined_hooks_demo.ini, all optional):
//
//   prepost=<a>,<b>,...  pre-hook + post-hook on each script (default
//                        stringsetloc,msgsetloc,scr_speaker,scr_battle,scr_damage,scr_heal: dialogue
//                        text, battle start, damage, healing). Every return must pair with
//                        its call (demo::Pairing); the first calls of each are logged with
//                        their arguments and results.
//   replace=<script>     native C++ replacement of DELTARUNE's i_ex(x) (default i_ex: the
//                        game's `x > 0 && instance_exists(x)` helper, called hundreds of
//                        times per frame), plus an observer and a post-hook on the same script.
//                        Order check per call: observer -> replacement -> post-hook, and the
//                        post-hook must see exactly the value the replacement returned.
//                        Arguments that are not numbers are declined (the GML body runs).
//   verify_every=<n>     every n-th handled i_ex call (default 64) also runs the GML body
//                        for comparison: the replacement calls i_ex again from C++ through
//                        script_execute (native entry, VM::Exec detour) while its own call is
//                        still open; the re-entrant call declines, so the body runs, and its
//                        result must equal the C++ one. This is a real script re-entering
//                        itself through its own replacement.
//   recurse=<script>     pre + post on a recursive script (default rp_sum, from the
//                        example/ReplaceProbe fixture; DELTARUNE has no recursive script on the
//                        play path - only scr_84_draw_menu in the debug menu). Skipped when
//                        the script does not exist.
//   recurse_add=<script> its callee rp_add gets an observer, a native replacement returning
//                        arg0 + arg1 (what the body returns, so rp_sum(10) stays 55) and a
//                        post-hook checking the result, inside the recursion.
//   hooks=0              register nothing; only measure frame times (perf baseline)
//   census=1             VM: also count calls per CScript (observe-all) and report the most
//                        called ones, and which CScript each hooked name resolved to
//   report_every=<n>     report every n frames (default 1800, 60 s at 30 fps)
//
// Every frame (EVENT_FRAME, no script running) it also checks that no post-hook record is
// left pending. Logs to <game>\combined_hooks_demo.log (appended, one line per event, pid in
// each line). README: example/CombinedProbe/README.md.
#include <script_hooks.hpp>
#include <append_log.hpp>
#include "demo_common.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>
using namespace Aurie;
using namespace YYTK;

static YYTKInterface* g_Yytk = nullptr;
static AurieModule* g_Module = nullptr;
static modloader::AppendLog g_Log;
static std::wstring g_Ini;
static bool g_Installed = false, g_Hooks = true;

static std::string Option(const wchar_t* key, const wchar_t* fallback = L"")
{
	return demo::Option(g_Ini, key, fallback);
}

static void Log(const char* fmt, ...)
{
	char buf[2048];
	va_list va; va_start(va, fmt); vsnprintf(buf, sizeof(buf), fmt, va); va_end(va);
	g_Log.Write("%s", buf);
}

static bool IsNumber(const RValue& v)
{
	return v.m_Kind == VALUE_REAL || v.m_Kind == VALUE_INT32 || v.m_Kind == VALUE_INT64 || v.m_Kind == VALUE_BOOL;
}

static std::string Show(const RValue& v)
{
	if (v.m_Kind == VALUE_UNDEFINED)
		return "undefined";
	if (IsNumber(v))
	{
		char b[64];
		snprintf(b, sizeof(b), "%s %g", v.GetKindName().c_str(), v.ToDouble());
		return b;
	}
	if (v.m_Kind == VALUE_STRING)
	{
		std::string s = v.ToString();
		if (s.size() > 60)
			s = s.substr(0, 57) + "...";
		return "\"" + s + "\"";
	}
	return v.GetKindName();
}

static std::string Args(const gm::ScriptCall& call, int max = 4)
{
	std::string out;
	for (int i = 0; i < call.argc && i < max; i++)
		out += (i ? ", " : "") + Show(*call.Arg(i));
	if (call.argc > max)
		out += ", ...";
	return out;
}

// --- timing ---------------------------------------------------------------------------------
static LARGE_INTEGER g_Freq;
static int64_t g_HookTicks = 0;   // QPC ticks spent inside this demo's hooks
struct HookTimer
{
	LARGE_INTEGER t0;
	HookTimer() { QueryPerformanceCounter(&t0); }
	~HookTimer()
	{
		LARGE_INTEGER t1;
		QueryPerformanceCounter(&t1);
		g_HookTicks += t1.QuadPart - t0.QuadPart;
	}
};

struct FrameStats
{
	uint64_t frames = 0, hitches = 0;   // hitch: a frame longer than 50 ms
	double sumMs = 0, maxMs = 0;
	int64_t hookTicks = 0;
	void Add(double ms)
	{
		frames++;
		sumMs += ms;
		maxMs = (std::max)(maxMs, ms);
		if (ms > 50)
			hitches++;
	}
};
static FrameStats g_Window, g_Total;
static LARGE_INTEGER g_LastFrame{};
static uint64_t g_Frames = 0, g_ReportEvery = 1800, g_PendingAtFrame = 0, g_MaxPending = 0;

// --- A: pre + post on the same script ---------------------------------------------------------
struct Watched
{
	std::string name;
	uint64_t pre = 0, post = 0, logged = 0;
};
static std::vector<Watched> g_Watched;   // reserved up front: hooks keep pointers into it
static demo::Pairing g_PrePost;

static void WatchPre(const gm::CallInfo& call, void* user)
{
	HookTimer t;
	static_cast<Watched*>(user)->pre++;
	g_PrePost.Pre(call);
}

static void WatchPost(const gm::ScriptCall& call, RValue& result, void* user)
{
	HookTimer t;
	Watched& w = *static_cast<Watched*>(user);
	w.post++;
	bool ok = g_PrePost.Post(call);
	if (!ok && g_PrePost.mismatched <= 10)
		Log("PAIRING MISMATCH (prepost): return of %s depth %d, open top %s depth %d", call.name, call.depth,
			g_PrePost.TopName(), g_PrePost.TopDepth());
	if (++w.logged <= 6)
		Log("prepost: %s(%s) -> %s  [depth %d]", call.name, Args(call).c_str(), Show(result).c_str(), call.depth);
}

// --- B: observer + native replacement + post-hook on i_ex ------------------------------------
static std::string g_Iex;
static uint64_t g_VerifyEvery = 64;
static uint64_t g_IexPre = 0, g_IexHandled = 0, g_IexHandledNative = 0, g_IexDeclined = 0, g_IexPost = 0,
	g_IexPostChecked = 0, g_IexPostMismatch = 0, g_IexOrderErrors = 0, g_Verified = 0, g_VerifyMismatch = 0,
	g_VerifyKindDiff = 0, g_InnerDeclines = 0, g_InnerObserved = 0;
static std::map<int, uint64_t> g_DeclinedKinds;   // argument kind -> declined calls
static bool g_InVerify = false;
// The open bytecode call of i_ex (it never nests itself on the bytecode path).
struct IexOpen { bool open = false, handled = false; int depth = 0; double value = 0; };
static IexOpen g_IexOpen;

static void IexPre(const gm::CallInfo& call, void*)
{
	HookTimer t;
	if (g_InVerify)
	{
		// The comparison call from IexReplace enters through VM::Exec, which fires the
		// observers of a replaced script too; it is not a bytecode call of its own.
		g_InnerObserved++;
		return;
	}
	g_IexPre++;
	if (g_IexOpen.open)
		g_IexOrderErrors++;   // the previous call never reached its post-hook
	g_IexOpen = { true, false, call.depth, 0 };
}

static RValue IexBody(RValue& arg)
{
	RValue index = g_Yytk->CallBuiltin("asset_get_index", { RValue(std::string_view(g_Iex)) });
	return g_Yytk->CallBuiltin("script_execute", { index, arg });
}

static bool IexReplace(const gm::ScriptCall& call, RValue& result, void*)
{
	HookTimer t;
	if (g_InVerify)
	{
		g_InnerDeclines++;   // the comparison call below: let the GML body answer
		return false;
	}
	RValue* a = call.Arg(0);
	if (!a || !IsNumber(*a))
	{
		g_IexDeclined++;
		g_DeclinedKinds[a ? (int)a->m_Kind : -1]++;
		if (call.vm && g_IexOpen.open)
			g_IexOpen.handled = false;
		return false;
	}
	// The GML body: if (arg0 > 0) return instance_exists(arg0); else return false;
	double x = a->ToDouble();
	result = x > 0 ? g_Yytk->CallBuiltin("instance_exists", { *a }) : RValue(false);
	if (!call.vm)
		g_IexHandledNative++;
	else
	{
		g_IexHandled++;
		if (!g_IexOpen.open || g_IexOpen.depth != call.depth)
			g_IexOrderErrors++;   // no observer call right before this replacement
		g_IexOpen.handled = true;
		g_IexOpen.value = result.ToDouble();
	}
	if (g_VerifyEvery && (g_IexHandled + g_IexHandledNative) % g_VerifyEvery == 0)
	{
		g_InVerify = true;
		RValue body = IexBody(*a);
		g_InVerify = false;
		g_Verified++;
		if (body.ToDouble() != result.ToDouble())
		{
			if (++g_VerifyMismatch <= 5)
				Log("VERIFY MISMATCH: %s(%s): C++ %s, GML body %s", call.name, Show(*a).c_str(),
					Show(result).c_str(), Show(body).c_str());
		}
		else if (body.m_Kind != result.m_Kind && ++g_VerifyKindDiff <= 3)
			Log("verify: %s(%s): same value, kinds differ: C++ %s, GML body %s", call.name, Show(*a).c_str(),
				Show(result).c_str(), Show(body).c_str());
		if (g_Verified <= 3)
			Log("verify: %s(%s) C++ %s == GML body %s (re-entered from its own replacement, depth %d)",
				call.name, Show(*a).c_str(), Show(result).c_str(), Show(body).c_str(), call.depth);
	}
	return true;
}

static void IexPost(const gm::ScriptCall& call, RValue& result, void*)
{
	HookTimer t;
	g_IexPost++;
	if (!g_IexOpen.open || g_IexOpen.depth != call.depth)
	{
		g_IexOrderErrors++;
		return;
	}
	if (g_IexOpen.handled)
	{
		g_IexPostChecked++;
		if (result.ToDouble() != g_IexOpen.value && ++g_IexPostMismatch <= 5)
			Log("POST MISMATCH: %s post-hook sees %s, the replacement returned %g", call.name,
				Show(result).c_str(), g_IexOpen.value);
	}
	g_IexOpen.open = false;
}

// --- C: recursion: pre/post on rp_sum, pre/replace/post on its callee rp_add -----------------
static std::string g_Rec, g_RecAdd;
static demo::Pairing g_RecPair;
static uint64_t g_RecTop = 0, g_RecTopBad = 0, g_AddPre = 0, g_AddRepl = 0, g_AddPost = 0, g_AddPostBad = 0;
static demo::StackTrack g_AddStack;   // rp_add called from rp_sum(1): one fixed call site

static void RecPre(const gm::CallInfo& call, void*)
{
	HookTimer t;
	g_RecPair.Pre(call);
}

static void RecPost(const gm::ScriptCall& call, RValue& result, void*)
{
	HookTimer t;
	if (!g_RecPair.Post(call) && g_RecPair.mismatched <= 10)
		Log("PAIRING MISMATCH (recurse): return of %s depth %d, open top %s depth %d", call.name, call.depth,
			g_RecPair.TopName(), g_RecPair.TopDepth());
	RValue* n = call.Arg(0);
	if (n && IsNumber(*n) && n->ToDouble() == 10)
	{
		g_RecTop++;
		if (result.ToDouble() != 55 && ++g_RecTopBad <= 5)
			Log("RECURSION MISMATCH: %s(10) returned %s, want 55", call.name, Show(result).c_str());
		if (g_RecTop <= 2)
			Log("recurse: %s(10) -> %s at depth %d, max depth so far %d", call.name, Show(result).c_str(),
				call.depth, g_RecPair.maxDepth);
	}
}

static void AddPre(const gm::CallInfo& call, void*)
{
	HookTimer t;
	g_AddPre++;
	g_RecPair.Pre(call);
}

static double Num(const gm::ScriptCall& call, int i)
{
	RValue* a = call.Arg(i);
	return a && IsNumber(*a) ? a->ToDouble() : 0;
}

static bool AddReplace(const gm::ScriptCall& call, RValue& result, void*)
{
	HookTimer t;
	g_AddRepl++;
	if (Num(call, 0) == 1)
		g_AddStack.Add(call.vm);
	result = RValue(Num(call, 0) + Num(call, 1));
	return true;
}

static void AddPost(const gm::ScriptCall& call, RValue& result, void*)
{
	HookTimer t;
	g_AddPost++;
	if (!g_RecPair.Post(call) && g_RecPair.mismatched <= 10)
		Log("PAIRING MISMATCH (recurse): return of %s depth %d, open top %s depth %d", call.name, call.depth,
			g_RecPair.TopName(), g_RecPair.TopDepth());
	if (result.ToDouble() != Num(call, 0) + Num(call, 1) && ++g_AddPostBad <= 5)
		Log("ADD MISMATCH: %s(%s) -> %s", call.name, Args(call).c_str(), Show(result).c_str());
}

// --- play state: log when a battle or a dialogue box starts and ends (DELTARUNE objects) ------
static uint64_t g_Battles = 0, g_Dialogues = 0;
static bool g_InBattle = false, g_InDialogue = false;

static bool Exists(const char* object)
{
	RValue obj = g_Yytk->CallBuiltin("asset_get_index", { RValue(object) });
	return IsNumber(obj) && obj.ToDouble() < 0 ? false
		: g_Yytk->CallBuiltin("instance_exists", { obj }).ToBoolean();
}

static void TrackPlayState()
{
	bool battle = Exists("obj_battlecontroller"), dialogue = Exists("obj_writer");
	if (battle != g_InBattle)
	{
		g_Battles += battle;
		Log("play: battle %s at frame %llu", battle ? "started" : "ended", (unsigned long long)g_Frames);
	}
	if (dialogue != g_InDialogue)
	{
		g_Dialogues += dialogue;
		Log("play: text writer %s at frame %llu", dialogue ? "opened" : "closed", (unsigned long long)g_Frames);
	}
	g_InBattle = battle;
	g_InDialogue = dialogue;
}

// --- census (diagnostic, census=1, VM only): calls per CScript, to check that the scripts the
// demo hooks are the ones the game calls ------------------------------------------------------
static bool g_Census = false;
static std::map<CScript*, uint64_t> g_CensusCalls;
static void CensusPre(const gm::CallInfo& call, void*) { g_CensusCalls[call.script]++; }

static void ReportCensus()
{
	std::vector<std::pair<CScript*, uint64_t>> top(g_CensusCalls.begin(), g_CensusCalls.end());
	std::sort(top.begin(), top.end(), [](auto& a, auto& b) { return a.second > b.second; });
	Log("  census: %zu distinct scripts called", top.size());
	for (size_t i = 0; i < top.size() && i < 15; i++)
		Log("    %8llu  %s  %p", (unsigned long long)top[i].second, top[i].first ? top[i].first->m_Name : "?",
			(void*)top[i].first);
	std::vector<std::string> names;
	for (const auto& w : g_Watched) names.push_back(w.name);
	if (!g_Iex.empty()) names.push_back(g_Iex);
	for (const std::string& n : names)
	{
		CScript* found = yyc::vm::Find(n);
		std::string seen;
		for (auto& [s, c] : g_CensusCalls)
			if (s && s->m_Name && (n == s->m_Name || ("gml_Script_" + n) == s->m_Name))
			{
				char b[96];
				snprintf(b, sizeof(b), " %p x%llu", (void*)s, (unsigned long long)c);
				seen += b;
			}
		Log("    %s: by name %p (%s), called as:%s", n.c_str(), (void*)found, found ? found->m_Name : "-",
			seen.empty() ? " (not called)" : seen.c_str());
		CScript* sc = nullptr;
		for (int i = 0; AurieSuccess(g_Yytk->GetScriptData(i, sc)); i++)
			if (sc && sc->m_Name && ("gml_Script_" + n) == sc->m_Name)
				Log("      script #%d %p: code %p functions %p", i, (void*)sc, (void*)sc->m_Code, (void*)sc->m_Functions);
	}
	std::map<std::string, int> counts;
	CScript* sc = nullptr;
	int total = 0;
	for (int i = 0; AurieSuccess(g_Yytk->GetScriptData(i, sc)); i++, total++)
		if (sc && sc->m_Name)
			counts[sc->m_Name]++;
	int dup = 0;
	std::string sample;
	for (auto& [name, c] : counts)
		if (c > 1 && ++dup <= 8)
			sample += " " + name + "x" + std::to_string(c);
	Log("    %d scripts, %zu names, %d names on more than one CScript:%s", total, counts.size(), dup, sample.c_str());
}

// --- install / report -------------------------------------------------------------------------
static void Install()
{
	AurieStatus s = gm::Init(g_Module, g_Yytk);
	gm::Runner r = gm::GetRunner();
	Log("gm::Init: %s, runner %s, owns hooks: %d", AurieStatusToString(s),
		r == gm::Runner::VM ? "VM" : r == gm::Runner::YYC ? "YYC" : "unknown", gm::OwnsHooks());
	RValue game = g_Yytk->CallBuiltin("game_display_name", {});
	Log("game: %s", Show(game).c_str());
	if (!AurieSuccess(s) || !g_Hooks)
	{
		Log("%s", g_Hooks ? "no hooks: gm::Init failed" : "hooks=0: perf baseline, nothing registered");
		return;
	}
	g_Census = Option(L"census") == "1" && r == gm::Runner::VM;
	if (g_Census)
		Log("census: observe-all %s", AurieStatusToString(gm::Observe("", CensusPre)));

	auto names = demo::Split(Option(L"prepost", L"stringsetloc,msgsetloc,scr_speaker,scr_battle,scr_damage,scr_heal"), ',');
	g_Watched.reserve(names.size());
	for (const std::string& n : names)
	{
		g_Watched.push_back({ n });
		Watched* w = &g_Watched.back();
		AurieStatus pre = gm::Observe(n, WatchPre, w);
		AurieStatus post = AurieSuccess(pre) ? gm::AddPostHook(n, WatchPost, w) : pre;
		Log("prepost %s: observe %s, post-hook %s", n.c_str(), AurieStatusToString(pre), AurieStatusToString(post));
	}

	g_Iex = Option(L"replace", L"i_ex");
	g_VerifyEvery = strtoull(Option(L"verify_every", L"64").c_str(), nullptr, 10);
	if (!g_Iex.empty())
	{
		// Separate statements: the registration order is part of what is tested.
		AurieStatus o = gm::Observe(g_Iex, IexPre);
		AurieStatus rp = gm::Replace(g_Iex, IexReplace);
		AurieStatus p = gm::AddPostHook(g_Iex, IexPost);
		Log("replace %s: observe %s, replace %s, post-hook %s, verify every %llu handled calls", g_Iex.c_str(),
			AurieStatusToString(o), AurieStatusToString(rp), AurieStatusToString(p), (unsigned long long)g_VerifyEvery);
	}

	g_Rec = Option(L"recurse", L"rp_sum");
	g_RecAdd = Option(L"recurse_add", L"rp_add");
	if (!g_Rec.empty())
	{
		AurieStatus o = gm::Observe(g_Rec, RecPre);
		AurieStatus p = AurieSuccess(o) ? gm::AddPostHook(g_Rec, RecPost) : o;
		Log("recurse %s: observe %s, post-hook %s%s", g_Rec.c_str(), AurieStatusToString(o), AurieStatusToString(p),
			o == AURIE_OBJECT_NOT_FOUND ? " (fixture not installed: copy example/ReplaceProbe's rp_probe script)" : "");
		if (AurieSuccess(o) && !g_RecAdd.empty())
		{
			AurieStatus ao = gm::Observe(g_RecAdd, AddPre);
			AurieStatus ar = gm::Replace(g_RecAdd, AddReplace);
			AurieStatus ap = gm::AddPostHook(g_RecAdd, AddPost);
			Log("recurse_add %s: observe %s, replace %s, post-hook %s", g_RecAdd.c_str(), AurieStatusToString(ao),
				AurieStatusToString(ar), AurieStatusToString(ap));
		}
	}
}

static void ReportPairing(const char* what, const demo::Pairing& p)
{
	Log("  %s: %llu calls, %llu returns, %llu mismatched, %llu unwound, %zu open now, max depth %d", what,
		(unsigned long long)p.calls, (unsigned long long)p.returns, (unsigned long long)p.mismatched,
		(unsigned long long)p.unwound, p.open.size(), p.maxDepth);
}

static void ReportFrames(const char* what, const FrameStats& f)
{
	if (!f.frames)
		return;
	Log("  %s: %llu frames, avg %.2f ms, max %.1f ms, %llu over 50 ms; hooks %.1f us/frame", what,
		(unsigned long long)f.frames, f.sumMs / f.frames, f.maxMs, (unsigned long long)f.hitches,
		f.hookTicks * 1e6 / g_Freq.QuadPart / f.frames);
}

static void Report()
{
	Log("report at frame %llu: %llu battles, %llu dialogues seen so far", (unsigned long long)g_Frames,
		(unsigned long long)g_Battles, (unsigned long long)g_Dialogues);
	ReportFrames("window", g_Window);
	ReportFrames("total", g_Total);
	Log("  frame-boundary check: %llu frames with post-hook records pending (max %llu)",
		(unsigned long long)g_PendingAtFrame, (unsigned long long)g_MaxPending);
	if (!g_Hooks)
		return;
	if (g_Census)
		ReportCensus();
	for (const Watched& w : g_Watched)
		Log("  prepost %s: %llu pre, %llu post", w.name.c_str(), (unsigned long long)w.pre, (unsigned long long)w.post);
	ReportPairing("prepost pairing", g_PrePost);
	if (!g_Iex.empty())
	{
		Log("  %s: %llu observed, %llu handled from bytecode + %llu from native code, %llu declined, %llu post-hooks "
			"(%llu checked against the replacement, %llu mismatched), %llu order errors", g_Iex.c_str(),
			(unsigned long long)g_IexPre, (unsigned long long)g_IexHandled, (unsigned long long)g_IexHandledNative,
			(unsigned long long)g_IexDeclined, (unsigned long long)g_IexPost, (unsigned long long)g_IexPostChecked,
			(unsigned long long)g_IexPostMismatch, (unsigned long long)g_IexOrderErrors);
		Log("  %s verify: %llu re-entrant body comparisons, %llu mismatched, %llu kind-only differences, %llu inner "
			"calls (observer %llu, replacement declined %llu)", g_Iex.c_str(), (unsigned long long)g_Verified,
			(unsigned long long)g_VerifyMismatch, (unsigned long long)g_VerifyKindDiff, (unsigned long long)g_Verified,
			(unsigned long long)g_InnerObserved, (unsigned long long)g_InnerDeclines);
		for (auto& [kind, n] : g_DeclinedKinds)
			Log("    declined argument kind %d: %llu", kind, (unsigned long long)n);
	}
	if (!g_Rec.empty())
	{
		ReportPairing("recurse pairing", g_RecPair);
		Log("  %s(10): %llu top-level returns, %llu wrong; %s: %llu pre, %llu replaced, %llu post, %llu wrong",
			g_Rec.c_str(), (unsigned long long)g_RecTop, (unsigned long long)g_RecTopBad, g_RecAdd.c_str(),
			(unsigned long long)g_AddPre, (unsigned long long)g_AddRepl, (unsigned long long)g_AddPost,
			(unsigned long long)g_AddPostBad);
		Log("  %s", g_AddStack.Describe("rp_add from rp_sum(1)").c_str());
	}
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

// Runs in an object event, i.e. in the game's step: install on the first one.
static void CodeCallback(FWCodeEvent&)
{
	if (g_Installed)
		return;
	g_Installed = true;
	Install();
}

static void FrameCallback(FWFrame&)
{
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	if (g_LastFrame.QuadPart)
	{
		double ms = (now.QuadPart - g_LastFrame.QuadPart) * 1000.0 / g_Freq.QuadPart;
		g_Window.Add(ms);
		g_Total.Add(ms);
	}
	g_LastFrame = now;
	g_Window.hookTicks += g_HookTicks;
	g_Total.hookTicks += g_HookTicks;
	g_HookTicks = 0;
	if (!g_Installed)
		return;
	g_Frames++;
	TrackPlayState();
	// No script runs between frames, so every post-hook record must have been paired or dropped.
	if (g_Hooks && gm::GetRunner() == gm::Runner::VM && gm::OwnsHooks())
	{
		size_t pending = yyc::vm::GetReturnStats().pending;
		if (pending)
		{
			if (++g_PendingAtFrame <= 3)
				Log("FRAME CHECK: %zu post-hook records pending at frame %llu", pending, (unsigned long long)g_Frames);
			g_MaxPending = (std::max)(g_MaxPending, (uint64_t)pending);
		}
	}
	if (g_ReportEvery && g_Frames % g_ReportEvery == 0)
	{
		Report();
		g_Window = {};
	}
}

EXPORTED AurieStatus ModuleInitialize(IN AurieModule* Module, IN const fs::path& ModulePath)
{
	UNREFERENCED_PARAMETER(ModulePath);
	g_Module = Module;
	g_Yytk = GetInterface();
	if (!g_Yytk)
		return AURIE_MODULE_DEPENDENCY_NOT_RESOLVED;
	QueryPerformanceFrequency(&g_Freq);
	wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
	std::wstring dir(exe); dir = dir.substr(0, dir.find_last_of(L"\\") + 1);
	g_Ini = dir + L"combined_hooks_demo.ini";
	g_Log.Open((dir + L"combined_hooks_demo.log").c_str(), "[CombinedHooksDemo] ");
	g_Hooks = Option(L"hooks", L"1") != "0";
	g_ReportEvery = strtoull(Option(L"report_every", L"1800").c_str(), nullptr, 10);
	char cmd[1024] = "";
	WideCharToMultiByte(CP_UTF8, 0, GetCommandLineW(), -1, cmd, sizeof(cmd), nullptr, nullptr);
	Log("CombinedHooksDemo start: %s", cmd);
	g_Yytk->CreateCallback(Module, EVENT_FRAME, FrameCallback, 0);
	g_Yytk->CreateCallback(Module, EVENT_OBJECT_CALL, CodeCallback, 0);
	return AURIE_SUCCESS;
}
