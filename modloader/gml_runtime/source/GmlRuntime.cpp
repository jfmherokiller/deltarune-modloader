// GmlRuntime.cpp - the process-wide GML runtime behind gml_runtime.hpp (ROADMAP 46).
//
// Compiled into every plugin that uses gml_runtime.hpp; only the copy in the first plugin whose
// gmlrt::Init runs is used (it publishes the Aurie interface "GmlRuntime"), the others attach.
// It owns the three things that must exist once per game process:
//   - the CLR (ClrHost: hostfxr cannot host a second runtime in one process),
//   - the linker (gmlo::Linker: link cache, and the runner string table it appends to),
//   - the compile cache (source text -> linked code).
#include <gml_runtime.hpp>
#include "ClrHost.hpp"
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

		// <exe folder>\mods\tools\compiler: where the loader's release ships the compiler.
		std::wstring DefaultCompilerDir()
		{
			wchar_t exe[MAX_PATH * 2]{};
			GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
			std::wstring dir = exe;
			dir.resize(dir.find_last_of(L"\\/") + 1);
			return dir + L"mods\\tools\\compiler";
		}

		void Send(TextFn fn, void* user, const std::string& text) { if (fn) fn(user, text.data(), text.size()); }

		class Runtime final : public GmlRuntimeInterface
		{
		public:
			Runtime(YYTKInterface* yytk, const Options& o)
				: m_Yytk(yytk),
				  m_CompilerDirW(o.compilerDir.empty() ? DefaultCompilerDir() : o.compilerDir),
				  m_CompilerDir(Narrow(m_CompilerDirW)),
				  m_DataWin(o.dataWin.empty() ? DefaultDataWin() : o.dataWin)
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

		private:
			YYTKInterface* m_Yytk;
			std::wstring m_CompilerDirW;
			std::string m_CompilerDir, m_DataWin;
			HMODULE m_Owner = nullptr;
			// compiler (any thread)
			ClrHost m_Clr;
			std::mutex m_ClrLock, m_InfoLock;
			std::atomic<int> m_State{CompilerNotStarted};
			std::atomic<CompileObjectFn> m_Compile{nullptr};
			std::string m_Info;
			// linker and cache (game thread)
			std::unique_ptr<gmlo::Linker> m_Linker;
			uint32_t m_RunnerStrings = 0;
			std::unordered_map<std::string, gmlo::Linked*> m_BySource;   // never freed, like the linked code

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
				m_Compile.store(fn);
				std::string text;
				const bool ok = CallCompiler("gml_GlobalScript_gmlrt_warm", "", text);
				SetInfo(text + " (" + std::to_string(GetTickCount64() - t0) + " ms)");
				if (!ok) m_Compile.store(nullptr);
				m_State.store(ok ? CompilerReady : CompilerFailed);
			}

			bool CallCompiler(const std::string& name, const std::string& source, std::string& text) const
			{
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
				if (auto it = m_BySource.find(key); it != m_BySource.end()) return it->second;
				const std::string entry = name.empty() ? "gml_GlobalScript_gmlrt_" + std::to_string(m_BySource.size()) : name;
				std::string text;
				if (!CallCompiler(entry, source, text)) { err = "compile: " + text; return nullptr; }
				gmlo::Object obj;
				if (!gmlo::Parse(text, obj, err)) return nullptr;
				gmlo::Linked* linked = m_Linker->Link(obj, err);
				if (linked) m_BySource.emplace(std::move(key), linked);
				return linked;
			}

			bool RunImpl(gmlo::Linked* code, CInstance* self, CInstance* other, RValue* result, std::string& err)
			{
				if (!code || !result) { err = "no code or result"; return false; }
				if (!ReadyImpl(err)) return false;
				if (!self) m_Yytk->GetGlobalInstance(&self);
				return m_Linker->Run(code, self, other ? other : self, *result, err);
			}
		};
	}

	GmlRuntimeInterface* detail::CreateOwner(Aurie::AurieModule* module, YYTKInterface* yytk, const Options& options)
	{
		if (!yytk) return nullptr;
		static Runtime* runtime = nullptr;   // one per process; never destroyed (linked code lives on)
		if (!runtime) runtime = new Runtime(yytk, options);
		if (!AurieSuccess(Aurie::ObCreateInterface(module, runtime, InterfaceName))) return nullptr;
		return runtime;
	}
}
