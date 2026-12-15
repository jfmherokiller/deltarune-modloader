// PostHookDemo - test mod for gm::AddPostHook (script_hooks.hpp): post-call hooks that see a
// script's return value and can replace it. Same DLL for VM and YYC runners.
//
// Options, [demo] in <game>\post_hook_demo.ini (all optional):
//   log=<script>             log the return value and arguments of its first 10 returns, and
//                            count all of them
//   replace=<script>=<value> the caller receives <value> instead (a number if it parses as
//                            one, else a string)
//   nest=<a>,<b>,...         pre- and post-hook each; log the first 60 events with their frame
//                            depth, and check that every return pairs with the last open call
//   pairall=1                VM only: the same pairing check over every script call
//   selfremove=<script>      a post-hook that removes itself from inside its 3rd call
//   frames=<n>               report after n frames (default 900)
//   screenshot=1             screen_save(post_hook_demo.png) after the report (ends DELTARUNE
//                            under Proton, so it is the last step)
// Logs to <game>\post_hook_demo.log; "demo done" marks the end.
#include <script_hooks.hpp>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>
using namespace Aurie;
using namespace YYTK;

static YYTKInterface* g_Yytk = nullptr;
static AurieModule* g_Module = nullptr;
static FILE* g_Log = nullptr;
static std::wstring g_Ini;
static uint64_t g_Frames = 0, g_ReportAt = 900;
static bool g_Installed = false, g_Reported = false, g_Finished = false;

static uint64_t g_Logged = 0, g_Replaced = 0, g_SelfRemoveCalls = 0, g_NestEvents = 0;
static std::string g_ReplaceValue;

// Pairing check: every pre-hook pushes (name, depth); every post-hook must find its call on top.
struct Open { const char* name; int depth; };
struct Pairing
{
	std::vector<Open> open;
	uint64_t calls = 0, returns = 0, mismatched = 0, unwound = 0;
	int maxDepth = 0;
	size_t maxOpen = 0;
};
static Pairing g_Nest, g_All;
static std::unordered_map<const char*, uint64_t> g_AllNames;   // pairall: calls per script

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
	DbgPrintEx(LOG_SEVERITY_INFO, "[PostHookDemo] %s", buf);
	if (g_Log) { fprintf(g_Log, "%s\n", buf); fflush(g_Log); }
}

static std::string Show(const RValue& v)
{
	if (v.m_Kind == VALUE_UNDEFINED)
		return "undefined";
	if (v.m_Kind == VALUE_REAL || v.m_Kind == VALUE_INT32 || v.m_Kind == VALUE_INT64 || v.m_Kind == VALUE_BOOL)
	{
		char b[64];
		snprintf(b, sizeof(b), "%s %g", v.GetKindName().c_str(), v.ToDouble());
		return b;
	}
	if (v.m_Kind == VALUE_STRING)
		return "string \"" + v.ToString() + "\"";
	return v.GetKindName();
}

static std::vector<std::string> Split(const std::string& s, char sep)
{
	std::vector<std::string> out;
	size_t start = 0;
	while (start <= s.size())
	{
		size_t end = s.find(sep, start);
		if (end == std::string::npos) end = s.size();
		if (end > start) out.push_back(s.substr(start, end - start));
		start = end + 1;
	}
	return out;
}

static void PairPre(Pairing& p, const gm::CallInfo& call)
{
	p.calls++;
	// VM: a new call at depth d means every open call at depth >= d already ended without a
	// post-hook (its frame was discarded by an exception unwind).
	while (!p.open.empty() && p.open.back().depth >= call.depth && gm::GetRunner() == gm::Runner::VM)
	{
		p.open.pop_back();
		p.unwound++;
	}
	p.open.push_back({ call.name, call.depth });
	p.maxOpen = (std::max)(p.maxOpen, p.open.size());
	p.maxDepth = (std::max)(p.maxDepth, call.depth);
}

// Returns false on a mismatch. Calls left open deeper than this return were discarded by an
// exception unwind (pre-hook seen, no post-hook): those are counted, not treated as errors.
static bool PairPost(Pairing& p, const gm::ReturnInfo& info)
{
	p.returns++;
	while (!p.open.empty() && p.open.back().depth > info.depth && gm::GetRunner() == gm::Runner::VM)
	{
		p.open.pop_back();
		p.unwound++;
	}
	if (p.open.empty() || p.open.back().depth != info.depth || strcmp(p.open.back().name, info.name))
	{
		if (++p.mismatched <= 10)
			Log("PAIRING MISMATCH: return of %s depth %d, open top %s depth %d", info.name, info.depth,
				p.open.empty() ? "-" : p.open.back().name, p.open.empty() ? -1 : p.open.back().depth);
		return false;
	}
	p.open.pop_back();
	return true;
}

static void LogPost(const gm::ReturnInfo& info, RValue& result, void*)
{
	if (++g_Logged > 10)
		return;
	std::string args;
	for (int i = 0; i < info.argc && i < 4; i++)
		args += (i ? ", " : "") + Show(*info.Arg(i));
	Log("log: %s(%s) returned %s  [self=%p depth=%d]", info.name, args.c_str(), Show(result).c_str(),
		(void*)info.self, info.depth);
}

static void ReplacePost(const gm::ReturnInfo& info, RValue& result, void*)
{
	std::string before = Show(result);
	char* end = nullptr;
	double d = strtod(g_ReplaceValue.c_str(), &end);
	if (!g_ReplaceValue.empty() && end && !*end)
		result = RValue(d);
	else
		result = RValue(std::string_view(g_ReplaceValue));
	if (++g_Replaced <= 5)
		Log("replace: %s returned %s, caller gets %s", info.name, before.c_str(), Show(result).c_str());
}

static void NestPre(const gm::CallInfo& call, void*)
{
	PairPre(g_Nest, call);
	if (++g_NestEvents <= 60)
		Log("nest: %*scall   %s depth %d", call.depth * 2, "", call.name, call.depth);
}

static void NestPost(const gm::ReturnInfo& info, RValue& result, void*)
{
	bool ok = PairPost(g_Nest, info);
	if (++g_NestEvents <= 60)
		Log("nest: %*sreturn %s depth %d -> %s%s", info.depth * 2, "", info.name, info.depth,
			Show(result).c_str(), ok ? "" : "  (MISMATCH)");
}

static void AllPre(const gm::CallInfo& call, void*)
{
	PairPre(g_All, call);
	g_AllNames[call.name]++;
	static bool probed = false;
	static std::string probe = Option(L"probe");
	if (!probed && !probe.empty() && call.script && !strcmp(call.name, probe.c_str()))
	{
		probed = true;
		CScript* named = yyc::vm::Find(probe);
		Log("probe %s: pushed CScript %p (code %p), by-name CScript %p (code %p)", probe.c_str(),
			(void*)call.script, (void*)call.script->m_Code, (void*)named, named ? (void*)named->m_Code : nullptr);
	}
}
static void AllPost(const gm::ReturnInfo& info, RValue&, void*) { PairPost(g_All, info); }

static std::string g_SelfRemove;
static void SelfRemovePost(const gm::ReturnInfo& info, RValue&, void*)
{
	if (++g_SelfRemoveCalls == 3)
		Log("selfremove: removing itself during call 3 of %s: %s", info.name,
			AurieStatusToString(gm::RemovePostHook(g_SelfRemove, SelfRemovePost)));
}

static void Install()
{
	AurieStatus s = gm::Init(g_Module, g_Yytk);
	gm::Runner r = gm::GetRunner();
	Log("gm::Init: %s, runner %s, owns hooks: %d", AurieStatusToString(s),
		r == gm::Runner::VM ? "VM" : r == gm::Runner::YYC ? "YYC" : "unknown", gm::OwnsHooks());
	if (!AurieSuccess(s))
		return;
	std::string name = Option(L"log");
	if (!name.empty())
		Log("post-hook log %s: %s", name.c_str(), AurieStatusToString(gm::AddPostHook(name, LogPost)));
	if (r == gm::Runner::VM && gm::OwnsHooks())
	{
		auto base = (uintptr_t)GetModuleHandleW(nullptr);
		Log("return path: ret exe+0x%llx, exit exe+0x%llx, VM_PopFrame exe+0x%llx",
			(unsigned long long)((uintptr_t)yyc::vm::RetHandlerAddress() - base),
			(unsigned long long)((uintptr_t)yyc::vm::ExitHandlerAddress() - base),
			(unsigned long long)((uintptr_t)yyc::vm::PopFrameAddress() - base));
	}
	std::string spec = Option(L"replace");
	size_t eq = spec.find('=');
	if (eq != std::string::npos)
	{
		g_ReplaceValue = spec.substr(eq + 1);
		Log("post-hook replace %s -> \"%s\": %s", spec.substr(0, eq).c_str(), g_ReplaceValue.c_str(),
			AurieStatusToString(gm::AddPostHook(spec.substr(0, eq), ReplacePost)));
	}
	for (const std::string& n : Split(Option(L"nest"), ','))
		Log("nest %s: observe %s, post-hook %s", n.c_str(), AurieStatusToString(gm::Observe(n, NestPre)),
			AurieStatusToString(gm::AddPostHook(n, NestPost)));
	if (Option(L"pairall") == "1")
		Log("pairall: observe %s, post-hook %s", AurieStatusToString(gm::Observe("", AllPre)),
			AurieStatusToString(gm::AddPostHook("", AllPost)));
	g_SelfRemove = Option(L"selfremove");
	if (!g_SelfRemove.empty())
		Log("selfremove %s: %s", g_SelfRemove.c_str(),
			AurieStatusToString(gm::AddPostHook(g_SelfRemove, SelfRemovePost)));
}

static void ReportPairing(const char* what, const Pairing& p)
{
	Log("%s: %llu calls, %llu returns, %llu mismatched, %llu unwound, %zu still open, max depth %d, max open %zu",
		what, (unsigned long long)p.calls, (unsigned long long)p.returns, (unsigned long long)p.mismatched,
		(unsigned long long)p.unwound, p.open.size(), p.maxDepth, p.maxOpen);
}

static void Report()
{
	Log("report after %llu frames:", (unsigned long long)g_Frames);
	Log("  log: %llu returns; replace: %llu returns replaced; selfremove: %llu calls (3 expected)",
		(unsigned long long)g_Logged, (unsigned long long)g_Replaced, (unsigned long long)g_SelfRemoveCalls);
	ReportPairing("  nest", g_Nest);
	ReportPairing("  pairall", g_All);
	std::vector<std::pair<const char*, uint64_t>> top(g_AllNames.begin(), g_AllNames.end());
	std::sort(top.begin(), top.end(), [](auto& a, auto& b) { return a.second > b.second; });
	for (size_t i = 0; i < top.size() && i < 15; i++)
		Log("    %8llu  %s", (unsigned long long)top[i].second, top[i].first);
	if (gm::GetRunner() == gm::Runner::VM && gm::OwnsHooks())
	{
		auto st = yyc::vm::GetReturnStats();
		Log("  return path: %zu pending, %llu paired, %llu dropped by VM_PopFrame, %llu stale",
			st.pending, (unsigned long long)st.paired, (unsigned long long)st.dropped,
			(unsigned long long)st.stale);
		auto& vs = yyc::vm::detail::S();
		for (auto& [script, w] : vs.watches)
			Log("  watch %s %p: %zu observers, %zu post (live %zu)", script->m_Name, (void*)script,
				w.observers.size(), w.post.items.size(), w.post.live);
		Log("  postAll %zu, postCount %zu", vs.postAll.items.size(), vs.postCount);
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
		Log("screen_save(post_hook_demo.png); the game may end here");
		RValue saved = g_Yytk->CallBuiltin("screen_save", { RValue("post_hook_demo.png") });
		Log("screen_save -> %s", saved.ToString().c_str());
	}
	Log("demo done");
}

static void FrameCallback(FWFrame&)
{
	if (++g_Frames == g_ReportAt && !g_Reported)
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
	g_Ini = dir + L"post_hook_demo.ini";
	g_Log = _wfsopen((dir + L"post_hook_demo.log").c_str(), L"w", _SH_DENYNO);
	std::string frames = Option(L"frames");
	if (!frames.empty())
		g_ReportAt = strtoull(frames.c_str(), nullptr, 10);
	Log("PostHookDemo start");
	g_Yytk->CreateCallback(Module, EVENT_FRAME, FrameCallback, 0);
	g_Yytk->CreateCallback(Module, EVENT_OBJECT_CALL, CodeCallback, 0);
	return AURIE_SUCCESS;
}
