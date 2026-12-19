// GmlRuntime.cpp - the process-wide GML runtime behind gml_runtime.hpp (ROADMAP 46).
//
// Compiled into every plugin that uses gml_runtime.hpp; only the copy in the first plugin whose
// gmlrt::Init runs is used (it publishes the Aurie interface "GmlRuntime"), the others attach.
// It owns the things that must exist once per game process:
//   - the CLR (ClrHost: hostfxr cannot host a second runtime in one process),
//   - the linker (gmlo::Linker: link cache, and the runner string table it appends to),
//   - the compile cache (source text -> linked code),
//   - the live replacements (ROADMAP 42): which script or code entry runs which linked code,
//     so that any plugin can revert them in any order.
// Needs modloader/yyc_interop/include on the include path (script_hooks.hpp).
#include <gml_runtime.hpp>
#include <script_hooks.hpp>
#include <runner_file_io.hpp>
#include "ClrHost.hpp"
#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")   // CommandLineToArgvW

namespace gmlrt
{
	namespace
	{
		std::string Narrow(const std::wstring& w)
		{
			int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
			std::string s(n > 0 ? n - 1 : 0, '\0');
			if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
			return s;
		}

		// data.win of this process: "-game <path>" on the command line, else data.win (cwd).
		std::string DefaultDataWin()
		{
			int argc = 0;
			LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
			std::wstring path;
			for (int i = 1; argv && i + 1 < argc; ++i) if (_wcsicmp(argv[i], L"-game") == 0) path = argv[i + 1];
			if (argv) LocalFree(argv);
			if (path.empty()) path = L"data.win";
			wchar_t full[MAX_PATH * 2]{};
			GetFullPathNameW(path.c_str(), MAX_PATH * 2, full, nullptr);
			return Narrow(full);
		}

		// The game's exe folder, with a trailing separator.
		std::wstring ExeDir()
		{
			wchar_t exe[MAX_PATH * 2]{};
			GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
			std::wstring dir = exe;
			dir.resize(dir.find_last_of(L"\\/") + 1);
			return dir;
		}

		// <exe folder>\mods\tools\compiler: where the loader's release ships the compiler.
		std::wstring DefaultCompilerDir() { return ExeDir() + L"mods\\tools\\compiler"; }

		// <exe folder>\mods\cache\gmlrt\profile-<hash of the data.win path>.txt: the code generation
		// profile of the live compile context (mods/cache is never a loose mod).
		std::string ProfileCachePath(const std::string& dataWin)
		{
			uint64_t h = 1469598103934665603ull;   // FNV-1a over the lower-cased path
			for (char ch : dataWin) { h ^= (uint8_t)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch); h *= 1099511628211ull; }
			char name[40];
			snprintf(name, sizeof(name), "profile-%016llx.txt", (unsigned long long)h);
			return Narrow(ExeDir() + L"mods\\cache\\gmlrt\\") + name;
		}

		bool LiveContextDisabledByEnv()
		{
			wchar_t v[16] = {};
			return GetEnvironmentVariableW(L"GMLRT_CONTEXT", v, 16) && _wcsicmp(v, L"datawin") == 0;
		}

		void Send(TextFn fn, void* user, const std::string& text) { if (fn) fn(user, text.data(), text.size()); }

		class Runtime;

		// A code entry (object event, ...) that live replacements patch in place: the game's own
		// field values, and the replacements applied to it (the newest, last, runs).
		struct LiveEntry;
		struct CodePatch
		{
			uint8_t* target = nullptr;   // the runner's CCode
			void* vmBuffer = nullptr;
			void* debugInfo = nullptr;
			void* compiledFn = nullptr;
			int32_t offset = 0, locals = 0, args = 0;
			std::vector<LiveEntry*> stack;
		};

		// One live replacement. Entries are reused after a revert, never freed: a script call
		// still running when it is reverted may hold the pointer (as gm::Replace's `user`).
		struct LiveEntry
		{
			Runtime* runtime = nullptr;
			int id = 0;
			bool script = false;
			std::string target;
			gmlo::Linked* code = nullptr;
			CodePatch* patch = nullptr;   // code entries
		};

		bool IsScriptTarget(const std::string& t)
		{
			return t.rfind("gml_", 0) != 0 || t.rfind("gml_Script_", 0) == 0;
		}

		std::string StatusText(Aurie::AurieStatus st) { return Aurie::AurieStatusToString(st); }

		int LiveLookup(int kind, const char* name, int* out);   // the compiler's name callback (below)

		class Runtime final : public GmlRuntimeInterface
		{
		public:
			Runtime(Aurie::AurieModule* module, YYTKInterface* yytk, const Options& o)
				: m_Module(module), m_Yytk(yytk),
				  m_CompilerDirW(o.compilerDir.empty() ? DefaultCompilerDir() : o.compilerDir),
				  m_CompilerDir(Narrow(m_CompilerDirW)),
				  m_DataWin(o.dataWin.empty() ? DefaultDataWin() : o.dataWin),
				  m_LiveWanted(o.liveContext && !LiveContextDisabledByEnv())
			{
				GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					reinterpret_cast<LPCWSTR>(&DefaultCompilerDir), &m_Owner);
			}

			Aurie::AurieStatus Create() override { return Aurie::AURIE_SUCCESS; }
			void Destroy() override {}
			void QueryVersion(short& major, short& minor, short& patch) override
			{
				major = InterfaceMajor; minor = InterfaceMinor; patch = 0;
			}

			bool Ready(TextFn err, void* user) override
			{
				std::string e;
				if (ReadyImpl(e)) return true;
				Send(err, user, e);
				return false;
			}

			void StartCompiler() override
			{
				int expected = CompilerNotStarted;
				if (!m_State.compare_exchange_strong(expected, CompilerStarting)) return;
				std::thread([this] { StartClr(); }).detach();
			}

			int CompilerState() override { return m_State.load(); }

			void CompilerInfo(TextFn out, void* user) override
			{
				std::lock_guard lock(m_InfoLock);
				Send(out, user, m_Info);
			}

			const char* DataWin() override { return m_DataWin.c_str(); }
			const char* CompilerDir() override { return m_CompilerDir.c_str(); }

			void* ManagedFunction(const char* type, const char* method, TextFn err, void* user) override
			{
				if (m_State.load() != CompilerReady) { Send(err, user, "the compiler runtime is not running"); return nullptr; }
				std::lock_guard lock(m_ClrLock);
				void* fn = m_Clr.Function(type, method);
				if (!fn) Send(err, user, m_Clr.Error());
				return fn;
			}

			bool CompileObject(const char* source, const char* name, TextFn out, void* user) override
			{
				std::string text;
				const bool ok = CallCompiler(name ? name : "", source ? source : "", text);
				Send(out, user, ok ? text : "compile: " + text);
				return ok;
			}

			gmlo::Linked* Compile(const char* source, const char* name, TextFn err, void* user) override
			{
				std::string e;
				gmlo::Linked* l = CompileImpl(source ? source : "", name ? name : "", e);
				if (!l) Send(err, user, e);
				return l;
			}

			gmlo::Linked* Load(const char* gmloText, TextFn err, void* user) override
			{
				std::string e;
				gmlo::Object obj;
				gmlo::Linked* l = nullptr;
				if (ReadyImpl(e) && gmlo::Parse(gmloText ? gmloText : "", obj, e)) l = m_Linker->Link(obj, e);
				if (!l) Send(err, user, e);
				return l;
			}

			bool Run(gmlo::Linked* code, CInstance* self, CInstance* other, RValue* result, TextFn err, void* user) override
			{
				std::string e;
				const bool ok = RunImpl(code, self, other, result, e);
				if (!ok) Send(err, user, e);
				return ok;
			}

			bool CompileAndRun(const char* source, CInstance* self, CInstance* other, RValue* result, TextFn err, void* user) override
			{
				std::string e;
				gmlo::Linked* code = CompileImpl(source ? source : "", "", e);
				const bool ok = code && RunImpl(code, self, other, result, e);
				if (!ok) Send(err, user, e);
				return ok;
			}

			void GetStats(Stats& s) override
			{
				s.compilerState = m_State.load();
				s.ready = m_Linker != nullptr;
				s.yyc = m_Linker && m_Linker->IsYYC();
				s.linkedObjects = m_Linker ? m_Linker->LinkedCount() : 0;
				s.cachedSources = m_BySource.size();
				s.runnerStrings = m_RunnerStrings;
				s.strings = m_Linker ? m_Linker->Strings().Count() : 0;
				s.image = m_Linker ? m_Linker->Strings().Image() : nullptr;
				s.stringTableSlot = m_Linker ? static_cast<void*>(m_Linker->Strings().TableSlot()) : nullptr;
				s.ownerModule = m_Owner;
			}

			bool RunScript(gmlo::Linked* code, CInstance* self, CInstance* other, int argc, RValue* args,
				RValue* result, TextFn err, void* user) override
			{
				std::string e;
				if (!result) { Send(err, user, "no result"); return false; }
				*result = RValue();
				const bool ok = RunScriptImpl(code, self, other, argc, args, result, e);
				if (!ok) Send(err, user, e);
				return ok;
			}

			int Replace(const char* target, gmlo::Linked* code, TextFn err, void* user) override
			{
				std::string e;
				const int id = ReplaceImpl(target ? target : "", code, e);
				if (!id) Send(err, user, e);
				return id;
			}

			bool Revert(int id, TextFn err, void* user) override
			{
				std::string e;
				const bool ok = RevertImpl(id, e);
				if (!ok) Send(err, user, e);
				return ok;
			}

			void GetLiveStats(LiveStats& s) override
			{
				s = {};
				for (auto& [id, e] : m_Live) (e->script ? s.activeScripts : s.activeCode)++;
				for (auto& [cc, p] : m_Patches) s.patchedCode += !p.stack.empty();
				s.codeEntries = m_CodeByName.size();
				s.applied = m_Applied;
				s.reverted = m_Reverted;
				s.scriptRuns = m_ScriptRuns;
			}

			// gm::Replace callback of a live script replacement: runs the linked code as the body.
			static bool ScriptCall(const gm::ScriptCall& call, RValue& result, void* user)
			{
				auto* e = static_cast<LiveEntry*>(user);
				gmlo::Linked* code = e->code;   // read once: the entry may be reverted and reused meanwhile
				Runtime* rt = e->runtime;
				if (!code || !rt->m_Exec) return false;
				rt->m_ScriptRuns++;
				CInstance* self = call.self;
				if (!self) rt->m_Yytk->GetGlobalInstance(&self);
				CInstance* other = call.other ? call.other : self;
				if (call.args || call.argc <= 0 || !call.argv)
				{
					rt->m_Exec(code->ccode, self, other, &result, nullptr, call.argc > 0 && call.args ? call.argc : 0,
						call.args, nullptr, nullptr);
					return true;
				}
				// YYC: the caller passes an array of pointers; VM::Exec wants the values in a row.
				// The values are moved in and back bit for bit, so ownership stays with the caller
				// (VM::Exec copies the arguments back after the code ran, also ones it assigned).
				struct alignas(16) Raw { unsigned char bytes[sizeof(RValue)]; };
				Raw fixed[16];
				std::vector<Raw> big;
				Raw* flat = fixed;
				if (call.argc > 16) { big.resize(call.argc); flat = big.data(); }
				for (int i = 0; i < call.argc; i++) memcpy(&flat[i], (const void*)call.argv[i], sizeof(RValue));
				rt->m_Exec(code->ccode, self, other, &result, nullptr, call.argc, reinterpret_cast<RValue*>(flat),
					nullptr, nullptr);
				for (int i = 0; i < call.argc; i++) memcpy((void*)call.argv[i], &flat[i], sizeof(RValue));
				return true;
			}

		private:
			Aurie::AurieModule* m_Module;
			YYTKInterface* m_Yytk;
			std::wstring m_CompilerDirW;
			std::string m_CompilerDir, m_DataWin;
			HMODULE m_Owner = nullptr;
			// compiler (any thread)
			ClrHost m_Clr;
			std::mutex m_ClrLock, m_InfoLock;
			std::atomic<int> m_State{CompilerNotStarted};
			std::atomic<CompileObjectFn> m_Compile{nullptr};
			std::atomic<CompileLiveFn> m_CompileLive{nullptr};
			bool m_LiveWanted = true;
			std::atomic<DWORD> m_GameThread{0};
			std::string m_Info;
			// linker and cache (game thread)
			std::unique_ptr<gmlo::Linker> m_Linker;
			uint32_t m_RunnerStrings = 0;
			// Compile cache entry. Objects that declare functions or call gml_Script_* functions are
			// linked again on a hit (a cheap linker-cache lookup unless a newer declaration of a
			// function they call exists), so they always call the newest declaration.
			struct Compiled
			{
				gmlo::Linked* linked = nullptr;
				gmlo::Object obj;          // kept only when relink is set
				bool relink = false;
			};
			std::unordered_map<std::string, Compiled> m_BySource;   // never freed, like the linked code
			// live replacement (game thread)
			yyc::vm::detail::PFN_Exec m_Exec = nullptr;
			bool m_ExecTried = false;
			std::vector<std::unique_ptr<LiveEntry>> m_Entries;   // every entry ever made, reused
			std::vector<LiveEntry*> m_FreeEntries;
			std::unordered_map<int, LiveEntry*> m_Live;           // id -> active replacement
			std::unordered_map<uint8_t*, CodePatch> m_Patches;    // node-based: CodePatch* stay valid
			std::unordered_map<std::string, uint8_t*> m_CodeByName;
			bool m_CodeListRead = false;
			std::string m_CodeListError;
			int m_NextId = 1;
			uint64_t m_Applied = 0, m_Reverted = 0, m_ScriptRuns = 0;

			void SetInfo(std::string info) { std::lock_guard lock(m_InfoLock); m_Info = std::move(info); }

			// Worker thread: start the CLR, find CompileObject, load the compile context (so the
			// first in-game compile does not stall a frame on it).
			void StartClr()
			{
				const auto t0 = GetTickCount64();
				CompileObjectFn fn = nullptr;
				std::string error;
				{
					std::lock_guard lock(m_ClrLock);
					if (!m_Clr.Start(m_CompilerDirW, L"LooseModCompiler")) error = "CLR start failed: " + m_Clr.Error();
					else if (!(fn = reinterpret_cast<CompileObjectFn>(m_Clr.Function(kCompilerType, kCompileObject))))
						error = "CompileObject lookup failed: " + m_Clr.Error();
				}
				if (!fn) { SetInfo(error + " (compiler " + m_CompilerDir + ")"); m_State.store(CompilerFailed); return; }
				// Live compile context (ROADMAP 44) when wanted and the compiler has it; else, or
				// when it cannot be set up, the data.win on disk.
				std::string live;
				if (m_LiveWanted && StartLiveContext(live))
				{
					// warm the compiler up (JIT) with a snippet that asks for no names
					std::string text;
					const bool warm = CallCompiler("gml_GlobalScript_gmlrt_warm", "return 0;", text);
					SetInfo(live + (warm ? "" : "; warm-up compile failed: " + text) + " (" + std::to_string(GetTickCount64() - t0) + " ms)");
					m_State.store(CompilerReady);
					return;
				}
				m_Compile.store(fn);
				std::string text;
				const bool ok = CallCompiler("gml_GlobalScript_gmlrt_warm", "", text);
				SetInfo(text + (live.empty() ? "" : " (" + live + ")") + " (" + std::to_string(GetTickCount64() - t0) + " ms)");
				if (!ok) m_Compile.store(nullptr);
				m_State.store(ok ? CompilerReady : CompilerFailed);
			}

			// Worker thread: sets up the live context. False with `why` when the compiler has no
			// live context exports (an older release) or it failed (no data.win and no cached profile).
			bool StartLiveContext(std::string& why)
			{
				SetLiveContextFn set = nullptr;
				CompileLiveFn compile = nullptr;
				{
					std::lock_guard lock(m_ClrLock);
					set = reinterpret_cast<SetLiveContextFn>(m_Clr.Function(kCompilerType, kSetLiveContext));
					compile = reinterpret_cast<CompileLiveFn>(m_Clr.Function(kCompilerType, kCompileLive));
				}
				if (!set || !compile) { why = "compiler without a live context, using the data.win"; return false; }
				m_LiveRuntime.store(this);
				std::vector<char> out(4096);
				const std::string cache = ProfileCachePath(m_DataWin);
				const int n = set(m_DataWin.c_str(), cache.c_str(), &LiveLookup, out.data(), (int)out.size());
				const std::string text(out.data(), (size_t)std::min<int>(n < 0 ? -n - 1 : n, (int)out.size() - 1));
				if (n < 0) { why = "live context failed: " + text + "; using the data.win"; return false; }
				m_CompileLive.store(compile);
				why = text;
				return true;
			}

		public:
			// The compiler's name lookups (LiveLookupKind). Code_Function_Find is a read of the
			// runner's tables, so built-ins and scripts answer on any thread; assets need
			// asset_get_index, so only on the game thread (the thread that last entered Compile).
			int Lookup(int kind, const char* name, int* out)
			{
				switch (kind)
				{
				case LookupBuiltinFunction:
				{
					int id = -1;
					return AurieSuccess(m_Yytk->GetNamedRoutineIndex(name, &id)) && id >= 0 && id < gmlo::kScriptIdBase ? 1 : 0;
				}
				case LookupScript:
				{
					int id = -1;
					if (!AurieSuccess(m_Yytk->GetNamedRoutineIndex(name, &id)) || id < gmlo::kScriptIdBase) return 0;
					out[0] = id - gmlo::kScriptIdBase;
					return 1;
				}
				case LookupAsset:
				{
					if (GetCurrentThreadId() != m_GameThread.load()) return -1;
					RValue index = m_Yytk->CallBuiltin("asset_get_index", { RValue(name) });
					int i = -1;
					if (index.m_Kind == VALUE_REF)   // GMS 2023.8+: a typed reference; the index is the low word
					{
						i = (int32_t)(uint32_t)(index.m_i64 & 0xFFFFFFFFu);
						if (i >= 0x1000000) i &= 0xFFFFFF;
					}
					else if (index.IsNumberConvertible())
						i = (int)index.ToDouble();
					if (i < 0) return 0;
					RValue type = m_Yytk->CallBuiltin("asset_get_type", { RValue(name) });
					if (!type.IsNumberConvertible()) return 0;
					out[0] = i;
					out[1] = (int)type.ToDouble();
					return 1;
				}
				}
				return -1;
			}

			static inline std::atomic<Runtime*> m_LiveRuntime{nullptr};

		private:

			bool CallCompiler(const std::string& name, const std::string& source, std::string& text) const
			{
				if (CompileLiveFn live = m_CompileLive.load())
				{
					std::vector<char> out(1 << 16);
					int n = live(name.c_str(), source.c_str(), out.data(), (int)out.size());
					if (n >= (int)out.size())   // too long for the buffer: once more with the reported size
					{
						out.resize((size_t)n + 1);
						n = live(name.c_str(), source.c_str(), out.data(), (int)out.size());
					}
					const int len = n < 0 ? -n - 1 : n;
					text.assign(out.data(), (size_t)std::min<int>(len, (int)out.size() - 1));
					return n >= 0;
				}
				CompileObjectFn compile = m_Compile.load();
				if (!compile)
				{
					const int s = m_State.load();
					text = s == CompilerStarting ? "the compiler is still starting" : s == CompilerNotStarted ? "the compiler was not started" : "no in-process compiler";
					return false;
				}
				std::vector<char> out(1 << 16);
				int n = compile(m_DataWin.c_str(), name.c_str(), source.c_str(), out.data(), (int)out.size());
				if (n >= (int)out.size())   // too long for the buffer: once more with the reported size
				{
					out.resize((size_t)n + 1);
					n = compile(m_DataWin.c_str(), name.c_str(), source.c_str(), out.data(), (int)out.size());
				}
				const int len = n < 0 ? -n - 1 : n;
				text.assign(out.data(), (size_t)std::min<int>(len, (int)out.size() - 1));
				return n >= 0;
			}

			bool ReadyImpl(std::string& err)
			{
				m_GameThread.store(GetCurrentThreadId());   // every caller is on the game thread
				if (m_Linker) return true;
				if (!gmlo::HasExecuteCodeObject(m_Yytk))
				{
					err = "this YYToolkit.dll has no ExecuteCodeObject (needs the fork, external/YYToolkit 85ce5b9+)";
					return false;
				}
				m_Linker = std::make_unique<gmlo::Linker>(m_Yytk);
				if (m_Linker->Strings().Discover()) m_RunnerStrings = m_Linker->Strings().Count();
				return true;
			}

			gmlo::Linked* CompileImpl(const std::string& source, const std::string& name, std::string& err)
			{
				if (!ReadyImpl(err)) return nullptr;
				std::string key = name;
				key.append(1, '\0').append(source);
				if (auto it = m_BySource.find(key); it != m_BySource.end())
				{
					Compiled& c = it->second;
					if (!c.relink) return c.linked;
					gmlo::Linked* linked = m_Linker->Link(c.obj, err);
					if (linked) c.linked = linked;
					return linked;
				}
				const std::string entry = name.empty() ? "gml_GlobalScript_gmlrt_" + std::to_string(m_BySource.size()) : name;
				std::string text;
				if (!CallCompiler(entry, source, text)) { err = "compile: " + text; return nullptr; }
				gmlo::Object obj;
				if (!gmlo::Parse(text, obj, err)) return nullptr;
				gmlo::Linked* linked = m_Linker->Link(obj, err);
				if (!linked) return nullptr;
				Compiled c{ linked };
				c.relink = !obj.children.empty();
				for (auto& r : obj.relocs)
					c.relink = c.relink || (r.kind == "func" && r.name.rfind("gml_Script_", 0) == 0);
				if (c.relink) c.obj = std::move(obj);
				m_BySource.emplace(std::move(key), std::move(c));
				return linked;
			}

			bool RunImpl(gmlo::Linked* code, CInstance* self, CInstance* other, RValue* result, std::string& err)
			{
				if (!code || !result) { err = "no code or result"; return false; }
				if (!ReadyImpl(err)) return false;
				if (!self) m_Yytk->GetGlobalInstance(&self);
				return m_Linker->Run(code, self, other ? other : self, *result, err);
			}

			// ---- live replacement --------------------------------------------------------

			bool ResolveExec(std::string& err)
			{
				if (!m_ExecTried)
				{
					m_ExecTried = true;
					m_Exec = yyc::vm::detail::FindExec();
				}
				if (!m_Exec) err = "VM::Exec not found (no function references \"script = %s\\n\")";
				return m_Exec != nullptr;
			}

			// Linked code as a function body: VM::Exec(code, self, other, result, locals = new,
			// argc, args) is how the runner itself starts a function from native code
			// (script_execute); Code_Execute would pass the interpreter's current arguments instead.
			bool RunScriptImpl(gmlo::Linked* code, CInstance* self, CInstance* other, int argc, RValue* args,
				RValue* result, std::string& err)
			{
				if (!code || !code->ccode) { err = "no linked code"; return false; }
				if (argc < 0 || (argc > 0 && !args)) { err = "bad arguments"; return false; }
				if (!ReadyImpl(err) || !ResolveExec(err)) return false;
				if (!self) m_Yytk->GetGlobalInstance(&self);
				m_Exec(code->ccode, self, other ? other : self, result, nullptr, argc, args, nullptr, nullptr);
				return true;
			}

			// name -> CCode from the runner's CCode list (filled when data.win loads).
			bool ReadCodeList(std::string& err)
			{
				if (!m_CodeListRead)
				{
					m_CodeListRead = true;
					std::string why;
					auto** head = reinterpret_cast<CCode**>(modloader::runner::ResolveCodeListHead(why));
					if (!head) m_CodeListError = "the runner's CCode list was not found (" + why + ")";
					else if (!*head || !(*head)->m_Name || strncmp((*head)->m_Name, "gml_", 4) != 0)
						m_CodeListError = "the CCode list head does not hold named code";
					else
						for (CCode* c = *head; c && m_CodeByName.size() < 1000000; c = c->m_Next)
							if (c->m_Name) m_CodeByName.emplace(c->m_Name, reinterpret_cast<uint8_t*>(c));
				}
				if (m_CodeByName.empty()) err = m_CodeListError;
				return !m_CodeByName.empty();
			}

			// Points the code entry at its newest replacement, or back at its own code.
			static void WritePatch(CodePatch& p)
			{
				uint8_t* t = p.target;
				if (p.stack.empty())
				{
					*(void**)(t + gmlo::kCCodeVmBuffer) = p.vmBuffer;
					*(void**)(t + gmlo::kCCodeDebugInfo) = p.debugInfo;
					*(void**)(t + gmlo::kCCodeCompiledFn) = p.compiledFn;
					*(int32_t*)(t + gmlo::kCCodeOffset) = p.offset;
					*(int32_t*)(t + gmlo::kCCodeLocals) = p.locals;
					*(int32_t*)(t + gmlo::kCCodeArgs) = p.args;
					return;
				}
				const auto* l = static_cast<const uint8_t*>(p.stack.back()->code->ccode);
				*(void**)(t + gmlo::kCCodeVmBuffer) = *(void* const*)(l + gmlo::kCCodeVmBuffer);
				*(void**)(t + gmlo::kCCodeDebugInfo) = nullptr;    // line info of the game's buffer
				*(void**)(t + gmlo::kCCodeCompiledFn) = nullptr;   // YYC: null selects the VM path
				*(int32_t*)(t + gmlo::kCCodeOffset) = 0;           // entry pc
				*(int32_t*)(t + gmlo::kCCodeLocals) = *(const int32_t*)(l + gmlo::kCCodeLocals);
				*(int32_t*)(t + gmlo::kCCodeArgs) = *(const int32_t*)(l + gmlo::kCCodeArgs);
			}

			CodePatch* PatchFor(const std::string& name, std::string& err)
			{
				if (!ReadCodeList(err)) return nullptr;
				auto it = m_CodeByName.find(name);
				if (it == m_CodeByName.end()) { err = "no code entry named " + name; return nullptr; }
				uint8_t* cc = it->second;
				const int32_t kind = *(const int32_t*)(cc + gmlo::kCCodeKind);
				if (kind != 1 && kind != 2) { err = name + " has code kind " + std::to_string(kind) + " (not GML)"; return nullptr; }
				auto [pit, added] = m_Patches.try_emplace(cc);
				CodePatch& p = pit->second;
				if (added || p.stack.empty())   // (re)capture the game's own fields
				{
					p.target = cc;
					p.vmBuffer = *(void**)(cc + gmlo::kCCodeVmBuffer);
					p.debugInfo = *(void**)(cc + gmlo::kCCodeDebugInfo);
					p.compiledFn = *(void**)(cc + gmlo::kCCodeCompiledFn);
					p.offset = *(int32_t*)(cc + gmlo::kCCodeOffset);
					p.locals = *(int32_t*)(cc + gmlo::kCCodeLocals);
					p.args = *(int32_t*)(cc + gmlo::kCCodeArgs);
				}
				return &p;
			}

			LiveEntry* NewEntry()
			{
				LiveEntry* e;
				if (!m_FreeEntries.empty()) { e = m_FreeEntries.back(); m_FreeEntries.pop_back(); }
				else { m_Entries.push_back(std::make_unique<LiveEntry>()); e = m_Entries.back().get(); }
				*e = LiveEntry{};
				e->runtime = this;
				return e;
			}

			int ReplaceImpl(const std::string& target, gmlo::Linked* code, std::string& err)
			{
				if (target.empty()) { err = "no target"; return 0; }
				if (!code || !code->ccode) { err = "no linked code"; return 0; }
				if (!ReadyImpl(err)) return 0;
				LiveEntry* e = NewEntry();
				e->target = target;
				e->code = code;
				e->script = IsScriptTarget(target);
				if (e->script)
				{
					Aurie::AurieStatus st = Aurie::AURIE_SUCCESS;
					if (!ResolveExec(err)) { m_FreeEntries.push_back(e); return 0; }
					if (!AurieSuccess(st = gm::Init(m_Module, m_Yytk)))
						err = "script hooks (GmScriptHooks): " + StatusText(st);
					else if (!AurieSuccess(st = gm::Replace(target, &Runtime::ScriptCall, e)))
						err = st == Aurie::AURIE_OBJECT_NOT_FOUND ? "no script named " + target
							: st == Aurie::AURIE_NOT_IMPLEMENTED ? "the GmScriptHooks owner (an older plugin) has no replacements (needs interface 1.2)"
							: "gm::Replace(" + target + "): " + StatusText(st);
					if (!AurieSuccess(st)) { m_FreeEntries.push_back(e); return 0; }
				}
				else
				{
					CodePatch* p = PatchFor(target, err);
					if (!p) { m_FreeEntries.push_back(e); return 0; }
					e->patch = p;
					p->stack.push_back(e);
					WritePatch(*p);
				}
				e->id = m_NextId++;
				m_Live.emplace(e->id, e);
				m_Applied++;
				return e->id;
			}

			bool RevertImpl(int id, std::string& err)
			{
				auto it = m_Live.find(id);
				if (it == m_Live.end()) { err = "no live replacement with id " + std::to_string(id); return false; }
				LiveEntry* e = it->second;
				if (e->script)
				{
					Aurie::AurieStatus st = gm::Unreplace(e->target, &Runtime::ScriptCall, e);
					if (!AurieSuccess(st)) { err = "gm::Unreplace(" + e->target + "): " + StatusText(st); return false; }
				}
				else
				{
					auto& s = e->patch->stack;
					s.erase(std::find(s.begin(), s.end(), e));
					WritePatch(*e->patch);
				}
				m_Live.erase(it);
				m_FreeEntries.push_back(e);
				m_Reverted++;
				return true;
			}
		};
	}

	namespace
	{
		int LiveLookup(int kind, const char* name, int* out)
		{
			Runtime* rt = Runtime::m_LiveRuntime.load();
			return rt && name && out ? rt->Lookup(kind, name, out) : -1;
		}
	}

	GmlRuntimeInterface* detail::CreateOwner(Aurie::AurieModule* module, YYTKInterface* yytk, const Options& options)
	{
		if (!yytk) return nullptr;
		static Runtime* runtime = nullptr;   // one per process; never destroyed (linked code lives on)
		if (!runtime) runtime = new Runtime(module, yytk, options);
		if (!AurieSuccess(Aurie::ObCreateInterface(module, runtime, InterfaceName))) return nullptr;
		return runtime;
	}
}
