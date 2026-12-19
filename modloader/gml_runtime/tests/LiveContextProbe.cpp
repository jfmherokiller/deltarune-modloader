// LiveContextProbe - test plugin for the live compile context (ROADMAP 44).
//
// The runtime's compiler takes names from the running game (built-in functions, scripts, assets;
// compiler/GmlObjectCompiler/LiveContext.cs), so snippets may use names that only loose mods or
// plugins add. Same DLL for VM and YYC runners; the snippets are per game, in
// <game>\gmlrt_livecontext.txt, one check per line:
//     label|GML body|expected result
// `expected` is compared with the result's string form; a leading `~` makes it a prefix, `*`
// accepts any result that is not an error. `@func:<name>` instead compiles the body only and
// checks that it calls <name> directly (a func relocation, i.e. call.i), not through a variable
// (callv): an unknown global function still runs through callv when self is the global instance. Lines starting with # are comments. `\n` in the body is
// a newline. Each body runs inside try/catch, so a GML runtime error comes back as "ERR <message>".
// On the game thread, once the compiler is up, with the global instance as self, it
//   1. logs the compiler info and checks that the live context is in use ("context live");
//   2. compiles, links and runs every check;
//   3. compiles a snippet naming an asset on a worker thread: it must fail with the "game thread"
//      error, not crash or resolve wrongly.
// Logs to <game>\gmlrt_livecontext.log; "probe done" marks the end. GMLRT_PROBE_END=1 calls game_end.
#include <gml_runtime.hpp>
#include <append_log.hpp>
#include <string>
#include <thread>
#include <vector>
using namespace Aurie;
using namespace YYTK;

namespace
{
	YYTKInterface* g_Yytk = nullptr;
	modloader::AppendLog g_Log;
	uint64_t g_Events = 0;
	int g_Checks = 0, g_Failures = 0;
	bool g_Done = false;
	std::wstring g_Dir;

	struct Case { std::string label, body, want; };

	void Check(bool ok, const std::string& what, const std::string& detail = {})
	{
		g_Checks++;
		g_Failures += !ok;
		g_Log.Write("check %s: %s%s%s", ok ? "PASS" : "FAIL", what.c_str(), detail.empty() ? "" : " - ", detail.c_str());
	}

	std::string ReadText(const std::wstring& path)
	{
		HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
		if (h == INVALID_HANDLE_VALUE) return {};
		std::string s;
		char buf[4096];
		DWORD n = 0;
		while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n) s.append(buf, n);
		CloseHandle(h);
		return s;
	}

	std::vector<Case> LoadCases()
	{
		std::vector<Case> cases;
		std::string text = ReadText(g_Dir + L"gmlrt_livecontext.txt");
		size_t at = 0;
		while (at < text.size())
		{
			size_t end = text.find('\n', at);
			std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
			at = end == std::string::npos ? text.size() : end + 1;
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (line.empty() || line[0] == '#') continue;
			const size_t a = line.find('|'), b = line.rfind('|');
			if (a == std::string::npos || b == a) { g_Log.Write("bad line: %s", line.c_str()); continue; }
			Case c{ line.substr(0, a), line.substr(a + 1, b - a - 1), line.substr(b + 1) };
			for (size_t p; (p = c.body.find("\\n")) != std::string::npos;) c.body.replace(p, 2, "\n");
			cases.push_back(std::move(c));
		}
		return cases;
	}

	bool Matches(const std::string& out, const std::string& want)
	{
		if (want == "*") return out.rfind("ERR ", 0) != 0;
		if (!want.empty() && want[0] == '~') return out.rfind(want.substr(1), 0) == 0;
		return out == want;
	}

	void Plan(CInstance* global)
	{
		const std::string info = gmlrt::CompilerInfo();
		Check(info.rfind("context live", 0) == 0, "compiler uses the live context", info);

		const auto cases = LoadCases();
		Check(!cases.empty(), "checks loaded from gmlrt_livecontext.txt", std::to_string(cases.size()) + " checks");
		for (const Case& c : cases)
		{
			if (c.want.rfind("@func:", 0) == 0)
			{
				const std::string fn = c.want.substr(6);
				gmlo::Object obj;
				std::string err;
				if (!gmlrt::CompileObject(c.body, "gml_GlobalScript_gmlrt_relocs", obj, err)) { Check(false, c.label, "compile: " + err); continue; }
				std::string funcs;
				bool found = false;
				for (auto& r : obj.relocs)
					if (r.kind == "func") { found = found || r.name == fn; funcs += (funcs.empty() ? "" : ",") + r.name; }
				Check(found, c.label, "func relocations: " + (funcs.empty() ? std::string("none") : funcs) + " (want " + fn + ")");
				continue;
			}
			const std::string source = "try {\n" + c.body + "\n} catch (_e) { return \"ERR \" + string(_e.message); }\n";
			std::string err;
			const auto t0 = GetTickCount64();
			gmlo::Linked* l = gmlrt::Compile(source, err);
			const auto ms = GetTickCount64() - t0;
			if (!l) { Check(false, c.label, "compile/link: " + err); continue; }
			RValue result;
			if (!gmlrt::Run(l, global, global, result, err)) { Check(false, c.label, "run: " + err); continue; }
			const std::string out = result.ToString();
			Check(Matches(out, c.want), c.label, out + " (want " + c.want + ", compile+link " + std::to_string(ms) + " ms)");
		}

		// Asset names resolve on the game thread only: a compile from another thread fails cleanly.
		std::string offErr;
		bool offOk = true;
		std::thread([&] {
			gmlo::Object obj;
			offOk = gmlrt::CompileObject("return some_name_lc + 1;", "gml_GlobalScript_gmlrt_offthread", obj, offErr);
		}).join();
		Check(!offOk && offErr.find("game thread") != std::string::npos, "worker-thread compile refuses asset lookups", offOk ? "compiled" : offErr);
	}

	void Step(CCode* code)
	{
		if (g_Done || ++g_Events < 300) return;   // let the game finish its first room
		if (!code || !code->m_Name || strncmp(code->m_Name, "gml_Object_", 11) != 0) return;
		const int state = gmlrt::CompilerState();
		if (state == gmlrt::CompilerStarting) return;
		g_Done = true;
		std::string err;
		g_Log.Write("runtime %s; compiler: %s", gmlrt::OwnsRuntime() ? "created by this plugin" : "attached", gmlrt::CompilerInfo().c_str());
		if (state != gmlrt::CompilerReady || !gmlrt::Ready(err)) { g_Log.Write("FAIL: runtime not usable: %s", err.c_str()); return; }
		g_Log.Write("%s runner", gmlrt::IsYYC() ? "YYC" : "VM");
		CInstance* global = nullptr;
		g_Yytk->GetGlobalInstance(&global);
		Plan(global);
		g_Log.Write("probe done: %d checks, %d failure(s)", g_Checks, g_Failures);
		wchar_t end[8] = {};
		if (GetEnvironmentVariableW(L"GMLRT_PROBE_END", end, 8) && end[0] == L'1')
		{
			g_Log.Write("calling game_end");
			g_Yytk->CallBuiltin("game_end", {});
		}
	}

	void CodeCallback(FWCodeEvent& event)
	{
		auto& [self, other, code, argc, args] = event.Arguments();
		Step(code);
	}
}

EXPORTED AurieStatus ModuleInitialize(IN AurieModule* Module, IN const fs::path& ModulePath)
{
	UNREFERENCED_PARAMETER(ModulePath);
	g_Yytk = GetInterface();
	if (!g_Yytk) return AURIE_MODULE_DEPENDENCY_NOT_RESOLVED;
	wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
	std::wstring dir(exe); dir = dir.substr(0, dir.find_last_of(L"\\") + 1);
	g_Dir = dir;
	DeleteFileW((dir + L"gmlrt_livecontext.log").c_str());
	g_Log.Open((dir + L"gmlrt_livecontext.log").c_str(), "[LiveContextProbe] ");
	const AurieStatus st = gmlrt::Init(Module, g_Yytk);
	g_Log.Write("gmlrt::Init: %s, %s", AurieStatusToString(st), gmlrt::OwnsRuntime() ? "created the runtime" : "attached");
	if (!AurieSuccess(st)) return st;
	return g_Yytk->CreateCallback(Module, EVENT_OBJECT_CALL, CodeCallback, 0);
}
