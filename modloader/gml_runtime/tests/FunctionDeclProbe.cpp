// FunctionDeclProbe - test plugin for functions declared in runtime GML (ROADMAP 43).
//
// Snippets that declare functions compile to child code entries; gmlo::Linker turns each into a
// new runner script (gmlo_link.hpp, RunnerScripts). Same DLL for VM and YYC runners. On the game
// thread, once the compiler is up, with the global instance as self, it
//   1. runs kDeclare (a function, a function with a static, a constructor with a static method, a
//      struct literal with a method, a method through a variable and script_execute) kRuns times,
//      and checks every result, that each run reuses the first link and that the script table
//      grew once (by the declared functions only);
//   2. runs kCaller, which calls rt_add and `new RtVec` declared by the earlier snippet;
//   3. runs kRedeclare (rt_add again, different body), then kCaller again: it must relink and call
//      the newest rt_add;
//   4. runs kThrow: a GML exception thrown inside a declared function, caught by the snippet.
// Logs to <game>\gmlrt_functions.log; "probe done" marks the end.
#include <gml_runtime.hpp>
#include <append_log.hpp>
#include <string>
#include <unordered_map>
using namespace Aurie;
using namespace YYTK;

namespace
{
	YYTKInterface* g_Yytk = nullptr;
	modloader::AppendLog g_Log;
	uint64_t g_Events = 0;
	int g_Checks = 0, g_Failures = 0;
	bool g_Done = false;
	constexpr int kRuns = 50;

	// One construct per snippet, run first so a failure names the construct. The body runs in a
	// try block, so a GML runtime error comes back as "ERR <message>".
	struct Step { const char* label; const char* decl; const char* body; const char* want; };
	constexpr Step kSteps[] = {
		{ "step call", "function rt_p(a) { return a + 1; }\n", "return string(rt_p(1));", "2" },
		{ "step method value", "function rt_q(a) { return a * 2; }\n", "var f = rt_q;\nreturn string(f(4));", "8" },
		{ "step constructor", "function RtA(_v) constructor { v = _v; }\n", "var o = new RtA(5);\nreturn string(o.v);", "5" },
		{ "step static", "function rt_s() { static n = 0; n += 1; return n; }\n", "return string(rt_s() * 10 + rt_s());", "12" },
		{ "step struct method", "", "var s = { k: 5, get: function() { return k * 2; } };\nreturn string(s.get());", "10" },
	};

	constexpr const char* kDeclare =
		"function rt_add(a, b) { return a + b; }\n"
		"function rt_counter() { static n = 0; n += 1; return n; }\n"
		"function RtVec(_x, _y) constructor {\n"
		"    x = _x; y = _y;\n"
		"    static len2 = function() { return x * x + y * y; };\n"
		"}\n"
		"var v = new RtVec(3, 4);\n"
		"var w = new RtVec(1, 1);\n"
		"var f = rt_add;\n"
		"var s = { k: 5, get: function() { return k * 2; } };\n"
		"rt_counter();\n"
		"rt_counter();\n"
		"var se = -1;\n"
		"try { se = script_execute(rt_add, 2, 3); } catch (_e) { se = -2; }\n"
		"return string(rt_add(2, 5) * 100 + v.len2()) + \"|\" + string(f(1, 1)) + \"|\" + string(rt_counter()) + \"|\"\n"
		"    + string(s.get()) + \"|\" + string(se) + \"|\" + string(w.len2());\n";
	constexpr const char* kCaller =
		"var q = new RtVec(1, 2);\n"
		"return string(rt_add(10, 4) * 1000 + q.len2());\n";
	constexpr const char* kRedeclare =
		"function rt_add(a, b) { return a - b; }\n"
		"return string(rt_add(10, 4));\n";
	constexpr const char* kThrow =
		"function rt_throw(m) { throw m; }\n"
		"var r = \"none\";\n"
		"try { rt_throw(\"boom\"); } catch (_e) { r = _e; }\n"
		"return r;\n";

	void Check(bool ok, const char* what, const std::string& detail = {})
	{
		g_Checks++;
		g_Failures += !ok;
		g_Log.Write("check %s: %s%s%s", ok ? "PASS" : "FAIL", what, detail.empty() ? "" : " - ", detail.c_str());
	}

	// Number of entries in the runner's script table: one past the last index GetScriptData
	// accepts (it refuses null entries too, so look 256 past the last hit).
	int ScriptCount(int from)
	{
		CScript* s = nullptr;
		int end = from;
		for (int i = from; i < end + 256; i++)
			if (AurieSuccess(g_Yytk->GetScriptData(i, s)) && s) end = i + 1;
		return end;
	}

	std::wstring g_Dir;   // game folder

	// Writes the linked bytecode and the child scripts of `l` to <game>\gmlrt_functions\<file>.bin/.txt
	// (fixtures for compiler/tests/test_gml_functions.py).
	void Dump(const gmlo::Linked* l, const std::string& file)
	{
		const std::wstring dir = g_Dir + L"gmlrt_functions\\";
		CreateDirectoryW(dir.c_str(), nullptr);
		auto write = [&](const std::string& ext, const void* data, size_t size) {
			HANDLE h = CreateFileW((dir + std::wstring(file.begin(), file.end()) + std::wstring(ext.begin(), ext.end())).c_str(),
				GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (h == INVALID_HANDLE_VALUE) return;
			DWORD n = 0;
			WriteFile(h, data, (DWORD)size, &n, nullptr);
			CloseHandle(h);
		};
		write(".bin", l->code, l->words * 4);
		std::string text = "name " + l->name + "\nlowered " + std::to_string(l->loweredScriptCalls) + "\n";
		for (auto& c : l->children)
			text += "child " + std::to_string(c.id) + " " + std::to_string(*(const int32_t*)((const uint8_t*)c.ccode + gmlo::kCCodeOffset)) + " " + c.name + "\n";
		write(".txt", text.data(), text.size());
	}

	bool Run(const char* label, const char* source, CInstance* global, std::string& out, gmlo::Linked** linked = nullptr)
	{
		std::string err;
		gmlo::Linked* l = gmlrt::Compile(source, err);
		if (!l) { Check(false, label, "compile/link: " + err); return false; }
		if (linked) *linked = l;
		static std::unordered_map<const gmlo::Linked*, int> dumped;
		if (dumped.emplace(l, 0).second)
		{
			std::string file = label;
			for (char& ch : file) if (ch == ' ') ch = '_';
			Dump(l, file);
		}
		RValue result;
		if (!gmlrt::Run(l, global, global, result, err)) { Check(false, label, "run: " + err); return false; }
		out = result.ToString();
		return true;
	}

	void LogChildren(const gmlo::Linked* l)
	{
		for (auto& c : l->children)
		{
			CScript* s = nullptr;
			const bool found = AurieSuccess(g_Yytk->GetScriptData(c.id - 100000, s)) && s;
			const char* name = found ? s->m_Name : nullptr;
			const bool sameCode = found && reinterpret_cast<void*>(s->m_Code) == c.ccode;
			Check(found && name && c.name == name && sameCode, ("script " + std::to_string(c.id)).c_str(),
				c.name + (found ? std::string(" -> ") + (name ? name : "(null)") + (sameCode ? ", m_Code = child CCode" : ", other m_Code") : " not in the table"));
		}
	}

	void Plan(CInstance* global)
	{
		std::string out;
		const int before = ScriptCount(0);
		g_Log.Write("script table: %d scripts before", before);

		// 0. one construct at a time
		for (const Step& s : kSteps)
		{
			g_Log.Write("running %s", s.label);
			const std::string source = std::string(s.decl) + "try {\n" + s.body + "\n} catch (_e) { return \"ERR \" + string(_e.message); }\n";
			if (!Run(s.label, source.c_str(), global, out)) return;
			Check(out == s.want, s.label, out + " (want " + s.want + ")");
		}

		// 1. declarations, kRuns times
		const int beforeDeclare = ScriptCount(before);
		gmlo::Linked* first = nullptr;
		for (int run = 1; run <= kRuns; run++)
		{
			gmlo::Linked* l = nullptr;
			if (!Run("declare", kDeclare, global, out, &l)) return;
			const std::string want = "725|2|" + std::to_string(3 * run) + "|10|5|2";
			if (run == 1)
			{
				first = l;
				Check(out == want, "declare run 1", out + " (want " + want + ")");
				// rt_add, rt_counter, RtVec, len2, get (+ the struct literal's own constructor, if the
				// compiler makes one)
				Check(l->children.size() >= 5, "declare: a script per declared function", std::to_string(l->children.size()) + " children");
				const int after = ScriptCount(beforeDeclare);
				Check(after == beforeDeclare + (int)l->children.size(), "script table grew by the children", std::to_string(beforeDeclare) + " -> " + std::to_string(after));
				LogChildren(l);
			}
			else if (out != want || l != first) { Check(false, ("declare run " + std::to_string(run)).c_str(), out + " (want " + want + ")" + (l != first ? ", relinked" : "")); return; }
		}
		Check(true, "declare: runs 2..50 gave the expected results from the first link");
		const int afterRuns = ScriptCount(beforeDeclare);
		Check(afterRuns == beforeDeclare + (int)first->children.size(), "repeat runs added no scripts", std::to_string(afterRuns));

		// 2. a later snippet calls the declared function and constructor
		gmlo::Linked* caller1 = nullptr;
		if (!Run("caller", kCaller, global, out, &caller1)) return;
		Check(out == "14005", "caller uses rt_add + RtVec declared earlier", out);

		// 3. redeclare rt_add, the caller relinks to the newest declaration
		gmlo::Linked* redecl = nullptr;
		if (!Run("redeclare", kRedeclare, global, out, &redecl)) return;
		Check(out == "6", "redeclared rt_add", out);
		LogChildren(redecl);
		gmlo::Linked* caller2 = nullptr;
		if (!Run("caller again", kCaller, global, out, &caller2)) return;
		Check(out == "6005" && caller2 != caller1, "caller relinked to the newest rt_add", out + (caller2 != caller1 ? " (new link)" : " (old link)"));

		// 4. a GML exception thrown inside a declared function
		if (!Run("throw", kThrow, global, out)) return;
		Check(out == "boom", "exception from a declared function caught by the snippet", out);

		g_Log.Write("script table: %d scripts after", ScriptCount(before));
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
		// GMLRT_PROBE_END=1: end the game now, so the runner's shutdown (Script_Free, which
		// releases the script table including the appended scripts) runs; the process must exit
		// on its own.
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
	DeleteFileW((dir + L"gmlrt_functions.log").c_str());
	g_Log.Open((dir + L"gmlrt_functions.log").c_str(), "[FunctionDeclProbe] ");
	const AurieStatus st = gmlrt::Init(Module, g_Yytk);
	g_Log.Write("gmlrt::Init: %s, %s", AurieStatusToString(st), gmlrt::OwnsRuntime() ? "created the runtime" : "attached");
	if (!AurieSuccess(st)) return st;
	return g_Yytk->CreateCallback(Module, EVENT_OBJECT_CALL, CodeCallback, 0);
}
