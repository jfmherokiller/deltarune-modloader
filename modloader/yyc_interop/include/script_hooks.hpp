// script_hooks.hpp - one script-hook API for both GameMaker runner types.
//
//   gm::Init(module, yytk);                     // once, on the game thread
//   gm::Observe("scr_foo", fn, user);           // fn runs before every call of scr_foo
//   gm::Observe("", fn, user);                  // ... before every script call
//   gm::Redirect("scr_foo", "scr_bar");         // calls of scr_foo run scr_bar instead
//   gm::AddPostHook("scr_foo", post, user);     // post runs when scr_foo returns and may
//                                               // replace the value the caller receives
//   gm::RemovePostHook("scr_foo", post, user);
//   gm::Replace("scr_foo", fn, user);           // C++ fn runs instead of scr_foo's body
//   gm::Unreplace("scr_foo", fn, user);
//   auto* h = gm::ReplaceWith("scr_foo", lambda); gm::Unreplace(h);   // std::function form
//
// Names: "scr_foo" means the function gml_Script_scr_foo (not the script file's top-level
// code, which GM 2.3+ also lists as "scr_foo"); the full runner name works too.
// Usage with code and the multi-mod rules: yyc_interop/README.md.
//
// Backends, chosen at run time from the GML built-in code_is_compiled():
//   VM  - vm_hooks.hpp: one hook on the interpreter's frame-push routine; post-hooks and
//         replacements add detours on the `ret`/`exit` opcode handlers and the frame-pop
//         routine, replacements also one on VM::Exec (calls from native code).
//   YYC - yyc_interop.hpp: inline detours on the compiled script functions. Observers,
//         post-hooks and replacements share a fixed pool of detour thunks (MaxYycObserved
//         scripts); observe-all and post-hook-all are not available on YYC, because they
//         would mean detouring every compiled script.
//
// Order for one call: observers (pre) -> replacements, newest first -> the script body (or
// its redirect target) if every replacement declined -> post-hooks. Pre- and post-hooks of
// one call pair up under recursion and nesting; on VM both carry the same frame `depth`.
//
// Replacement rules:
//   - Observers always fire and cannot cancel a call. To cancel or short-circuit a call,
//     register a replacement: it decides per call whether to handle it (return true with
//     its result) or decline (return false).
//   - Several replacements of one script (several mods) form a chain, newest first. Each
//     decline passes the call on to the next older one and finally to the body. Registering
//     a replacement on a script that already has one is allowed and logs a warning
//     ("GmScriptHooks.log" under mods/data/GmScriptHooks/logs, plus OutputDebugString).
//   - Post-hooks fire for replaced calls too and see the replacement's result.
//   - A redirect is applied before replacements; the replacements (and observers and
//     post-hooks) of the script that actually runs apply.
//   - A script has at most one redirect. A second Redirect of the same script to another
//     target replaces the first (the last registration wins, as for loose files) and logs a
//     warning to the same log.
//   - Observers and post-hooks never conflict: every registration runs, in registration
//     order (plugin load order), and each post-hook sees the value left by the one before.
//
// Scripts only (gml_Script_*). Object events go through Code_Execute on both runners and are
// already covered by YYToolkit's EVENT_OBJECT_CALL.
//
// One set of hooks per process: the first plugin whose gm::Init runs installs the hooks and
// publishes them as the Aurie interface "GmScriptHooks"; every later plugin's gm::Init finds
// that interface and registers its observers, redirects, post-hooks and replacements there.
// Without this, each plugin would hook the same routine again and the hooks would see each
// other's redirects in load order. Interface 1.1 added post-hooks, 1.2 replacements; against an
// older owner (an older plugin loaded first) the newer calls return AURIE_NOT_IMPLEMENTED.
#pragma once
#include <yyc_interop.hpp>
#include <vm_hooks.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <utility>
#include <unordered_map>
#include <string>

namespace gm
{
	using namespace YYTK;
	using CallInfo = yyc::vm::CallInfo;
	using Observer = yyc::vm::Observer;
	using ScriptCall = yyc::vm::ScriptCall;
	using ReturnInfo = yyc::vm::ReturnInfo;
	using PostObserver = yyc::vm::PostObserver;
	using Replacement = yyc::vm::Replacement;
	enum class Runner { Unknown, VM, YYC };

	constexpr size_t MaxYycObserved = 128;
	// Call counting (EnableCallCounting) on YYC takes at most this many of the pool's slots, so
	// observers, post-hooks and replacements (gmlrt::ApplyLive of a script) always find one.
	constexpr size_t MaxYycCounted = 64;
	constexpr const char* InterfaceName = "GmScriptHooks";
	constexpr short InterfaceMajor = 1, InterfaceMinor = 4;

	// Counting is opt-in because a full VM observer has a cost on every script call. The
	// snapshot callback is invoked on the game thread and its name is valid only for that call.
	struct CallCount { const char* name; uint64_t calls; uintptr_t address; };
	using CallCountVisitor = void (*)(const CallCount&, void*);

	// The shared hook set (see above). Strings are NUL-terminated; empty name = every script.
	// New methods go at the end only: plugins built against an older version call through
	// this vtable.
	struct ScriptHooksInterface : Aurie::AurieInterfaceBase
	{
		virtual Runner GetRunner() = 0;
		virtual Aurie::AurieStatus Observe(const char* name, Observer fn, void* user) = 0;
		virtual Aurie::AurieStatus Redirect(const char* name, const char* replacement) = 0;
		// 1.1
		virtual Aurie::AurieStatus AddPostHook(const char* name, PostObserver fn, void* user) = 0;
		virtual Aurie::AurieStatus RemovePostHook(const char* name, PostObserver fn, void* user) = 0;
		// 1.2
		virtual Aurie::AurieStatus Replace(const char* name, Replacement fn, void* user) = 0;
		virtual Aurie::AurieStatus Unreplace(const char* name, Replacement fn, void* user) = 0;
		// 1.3: shared, opt-in call counters. No backend-specific consumer paths.
		virtual Aurie::AurieStatus EnableCallCounting() = 0;
		virtual Aurie::AurieStatus ResetCallCounts() = 0;
		virtual Aurie::AurieStatus VisitCallCounts(CallCountVisitor fn, void* user) = 0;
		// 1.4: how many replacements (Replace) `name` has, by every plugin. Live decompilation
		// (ROADMAP 68) refuses a script whose running code is a native replacement.
		virtual Aurie::AurieStatus ReplacementCount(const char* name, size_t& count) = 0;
	};

	namespace detail
	{
		struct Slot
		{
			const char* name = nullptr;
			void* code = nullptr;
			PFUNC_YYGMLScript original = nullptr;
			std::vector<std::pair<Observer, void*>> observers;
			yyc::vm::detail::PostList post;                          // nulled entries = removed
			yyc::vm::detail::HookList<Replacement> replace;         // newest last
		};
		struct State
		{
			Runner runner = Runner::Unknown;
			ScriptHooksInterface* shared = nullptr;   // the process-wide hook set
			short sharedMinor = 0;
			Aurie::AurieModule* module = nullptr;
			std::array<Slot, MaxYycObserved> slots;
			size_t used = 0;
			bool counting = false;
			std::unordered_map<std::string, uint64_t> callCounts;
		};
		inline State& S() { static State s; return s; }

		// Erases removed (nulled) entries of a YYC slot list once no hook list is iterating.
		template <class L>
		inline void CompactIdle(L& list)
		{
			if (list.items.size() != list.live && yyc::vm::detail::S().firing == 0)
				std::erase_if(list.items, [](const auto& p) { return p.first == nullptr; });
		}

		template <size_t I>
		RValue& Thunk(CInstance* self, CInstance* other, RValue& result, int argc, RValue** argv)
		{
			namespace vd = yyc::vm::detail;
			Slot& slot = S().slots[I];
			CallInfo call{ nullptr, slot.name, self, other, argc };
			for (size_t i = 0; i < slot.observers.size(); i++)
			{
				auto [fn, user] = slot.observers[i];
				fn(call, user);
			}
			ScriptCall info{ nullptr, slot.name, self, other, argc, nullptr, argv, 0 };
			RValue* r = &result;
			if (!slot.replace.empty())
			{
				RValue value;
				bool handled = vd::RunReplacements(slot.replace, info, value);
				CompactIdle(slot.replace);
				if (handled)
				{
					// The caller's result slot is written the way compiled code writes it: the
					// value is moved in without freeing what the slot held.
					vd::MoveInto(&result, value);
					r = nullptr;
				}
			}
			if (r)
				r = &slot.original(self, other, result, argc, argv);
			else
				r = &result;
			if (!slot.post.empty())
			{
				vd::Fire(slot.post, info, *r);
				CompactIdle(slot.post);
			}
			return *r;
		}

		template <size_t... I>
		constexpr std::array<PFUNC_YYGMLScript, sizeof...(I)> MakeThunks(std::index_sequence<I...>)
		{
			return { &Thunk<I>... };
		}
		inline const auto& Thunks()
		{
			static const auto t = MakeThunks(std::make_index_sequence<MaxYycObserved>{});
			return t;
		}

		inline const yyc::Function* FindYycScript(std::string_view name)
		{
			const yyc::Function* f = yyc::Functions().Find(name);
			return f && !strncmp(f->name, "gml_Script_", 11) ? f : nullptr;
		}

		// The thunk slot detouring `name` on YYC, created (and the detour installed) on first use.
		inline Aurie::AurieStatus YycSlot(std::string_view name, Slot*& out)
		{
			State& s = S();
			const yyc::Function* f = FindYycScript(name);
			if (!f)
				return Aurie::AURIE_OBJECT_NOT_FOUND;
			for (size_t i = 0; i < s.used; i++)
				if (s.slots[i].code == f->code)
				{
					out = &s.slots[i];
					return Aurie::AURIE_SUCCESS;
				}
			if (s.used == MaxYycObserved)
				return Aurie::AURIE_INSUFFICIENT_MEMORY;
			Slot& slot = s.slots[s.used];
			slot.name = f->name;
			slot.code = f->code;
			PVOID trampoline = nullptr;
			Aurie::AurieStatus st = Aurie::MmCreateHook(s.module, f->name, f->code,
				reinterpret_cast<PVOID>(Thunks()[s.used]), &trampoline);
			if (!AurieSuccess(st))
			{
				slot = {};
				return st;
			}
			slot.original = reinterpret_cast<PFUNC_YYGMLScript>(trampoline);
			s.used++;
			out = &slot;
			return Aurie::AURIE_SUCCESS;
		}

		inline Aurie::AurieStatus LocalObserve(std::string_view name, Observer fn, void* user)
		{
			detail::State& s = detail::S();
			if (s.runner == Runner::VM)
				return yyc::vm::Observe(name, fn, user);
			if (s.runner != Runner::YYC)
				return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
			if (!fn)
				return Aurie::AURIE_INVALID_PARAMETER;
			if (name.empty())
				return Aurie::AURIE_NOT_IMPLEMENTED;
			Slot* slot = nullptr;
			Aurie::AurieStatus st = YycSlot(name, slot);
			if (AurieSuccess(st))
				slot->observers.emplace_back(fn, user);
			return st;
		}

		// On YYC a script that is redirected cannot also be observed, post-hooked or replaced
		// (all are detours on its entry). A new redirect of an already redirected script
		// replaces the old detour (last registration wins, with a warning), as on VM.
		inline Aurie::AurieStatus LocalRedirect(std::string_view name, std::string_view replacement)
		{
			detail::State& s = detail::S();
			if (s.runner == Runner::VM)
				return yyc::vm::Redirect(name, replacement);
			if (s.runner != Runner::YYC)
				return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
			const yyc::Function* f = detail::FindYycScript(name);
			if (!f)
				return Aurie::AURIE_OBJECT_NOT_FOUND;
			std::string id = std::string("redirect:") + f->name;
			if (replacement.empty())
				return Aurie::MmRemoveHook(s.module, id.c_str());
			const yyc::Function* with = detail::FindYycScript(replacement);
			if (!with)
				return Aurie::AURIE_OBJECT_NOT_FOUND;
			if (AurieSuccess(Aurie::MmHookExists(s.module, id)))
			{
				yyc::vm::detail::Warn("[GmScriptHooks] %s was already redirected; the redirect to %s "
					"replaces it", f->name, with->name);
				Aurie::MmRemoveHook(s.module, id);
			}
			PVOID trampoline = nullptr;
			return Aurie::MmCreateHook(s.module, id.c_str(), f->code, with->code, &trampoline);
		}

		inline Aurie::AurieStatus LocalAddPostHook(std::string_view name, PostObserver fn, void* user)
		{
			detail::State& s = detail::S();
			if (s.runner == Runner::VM)
				return yyc::vm::AddPostHook(name, fn, user);
			if (s.runner != Runner::YYC)
				return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
			if (!fn)
				return Aurie::AURIE_INVALID_PARAMETER;
			if (name.empty())
				return Aurie::AURIE_NOT_IMPLEMENTED;
			Slot* slot = nullptr;
			Aurie::AurieStatus st = YycSlot(name, slot);
			if (AurieSuccess(st))
			{
				slot->post.items.emplace_back(fn, user);
				slot->post.live++;
			}
			return st;
		}

		inline Aurie::AurieStatus LocalRemovePostHook(std::string_view name, PostObserver fn, void* user)
		{
			detail::State& s = detail::S();
			if (s.runner == Runner::VM)
				return yyc::vm::RemovePostHook(name, fn, user);
			if (s.runner != Runner::YYC)
				return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
			const yyc::Function* f = FindYycScript(name);
			for (size_t i = 0; f && i < s.used; i++)
				if (s.slots[i].code == f->code && yyc::vm::detail::RemoveFrom(s.slots[i].post, fn, user))
					return Aurie::AURIE_SUCCESS;
			return Aurie::AURIE_OBJECT_NOT_FOUND;
		}

		inline Aurie::AurieStatus LocalReplace(std::string_view name, Replacement fn, void* user)
		{
			detail::State& s = detail::S();
			if (s.runner == Runner::VM)
				return yyc::vm::Replace(name, fn, user);
			if (s.runner != Runner::YYC)
				return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
			if (!fn || name.empty())
				return Aurie::AURIE_INVALID_PARAMETER;
			Slot* slot = nullptr;
			Aurie::AurieStatus st = YycSlot(name, slot);
			if (!AurieSuccess(st))
				return st;
			if (!slot->replace.empty())
				yyc::vm::detail::Warn("[GmScriptHooks] %s already has %zu replacement(s); the new one "
					"runs first, older ones only see the calls it declines", slot->name, slot->replace.live);
			slot->replace.items.emplace_back(fn, user);
			slot->replace.live++;
			return Aurie::AURIE_SUCCESS;
		}

		inline Aurie::AurieStatus LocalUnreplace(std::string_view name, Replacement fn, void* user)
		{
			detail::State& s = detail::S();
			if (s.runner == Runner::VM)
				return yyc::vm::Unreplace(name, fn, user);
			if (s.runner != Runner::YYC)
				return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
			const yyc::Function* f = FindYycScript(name);
			for (size_t i = 0; f && i < s.used; i++)
				if (s.slots[i].code == f->code && yyc::vm::detail::RemoveFrom(s.slots[i].replace, fn, user))
					return Aurie::AURIE_SUCCESS;
			return Aurie::AURIE_OBJECT_NOT_FOUND;
		}

		inline Aurie::AurieStatus LocalEnableCallCounting()
		{
			State& s = S();
			if (s.counting) return Aurie::AURIE_SUCCESS;
			auto count = [](const CallInfo& call, void*) { if (call.name) ++S().callCounts[call.name]; };
			if (s.runner == Runner::VM) {
				const auto st = yyc::vm::Observe("", count, nullptr);
				if (AurieSuccess(st)) s.counting = true;
				return st;
			}
			if (s.runner != Runner::YYC) return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
			// YYC has no observe-all detour. The shared layer installs its bounded pool over
			// named script entries; the panel sees the same counter API on both runners.
			Aurie::AurieStatus result = Aurie::AURIE_SUCCESS;
			yyc::Functions().ForEach([&](const yyc::Function& f) {
				if (!strncmp(f.name, "gml_Script_", 11) && s.used < MaxYycCounted && AurieSuccess(result)) result = LocalObserve(f.name, count, nullptr);
			});
			if (AurieSuccess(result)) s.counting = true;
			return result;
		}
		inline Aurie::AurieStatus LocalResetCallCounts() { S().callCounts.clear(); return Aurie::AURIE_SUCCESS; }
		inline Aurie::AurieStatus LocalVisitCallCounts(CallCountVisitor fn, void* user)
		{
			if (!fn) return Aurie::AURIE_INVALID_PARAMETER;
			State& s = S();
			for (const auto& [name, calls] : s.callCounts) {
				uintptr_t address = 0;
				if (s.runner == Runner::YYC) { if (const auto* f = yyc::Functions().Find(name)) address = reinterpret_cast<uintptr_t>(f->code); }
				fn({name.c_str(), calls, address}, user);
			}
			return Aurie::AURIE_SUCCESS;
		}

		inline Aurie::AurieStatus LocalReplacementCount(std::string_view name, size_t& count)
		{
			count = 0;
			State& s = S();
			if (s.runner == Runner::VM)
			{
				if (!yyc::vm::Find(name)) return Aurie::AURIE_OBJECT_NOT_FOUND;
				count = yyc::vm::ReplacementCount(name);
				return Aurie::AURIE_SUCCESS;
			}
			if (s.runner != Runner::YYC) return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
			const yyc::Function* f = FindYycScript(name);
			if (!f) return Aurie::AURIE_OBJECT_NOT_FOUND;
			for (size_t i = 0; i < s.used; i++)
				if (s.slots[i].code == f->code) count = s.slots[i].replace.live;
			return Aurie::AURIE_SUCCESS;
		}

		struct LocalHooks final : ScriptHooksInterface
		{
			Aurie::AurieStatus Create() override { return Aurie::AURIE_SUCCESS; }
			void Destroy() override {}
			void QueryVersion(short& major, short& minor, short& patch) override
			{
				major = InterfaceMajor; minor = InterfaceMinor; patch = 0;
			}
			Runner GetRunner() override { return S().runner; }
			Aurie::AurieStatus Observe(const char* name, Observer fn, void* user) override
			{
				return LocalObserve(name ? name : "", fn, user);
			}
			Aurie::AurieStatus Redirect(const char* name, const char* replacement) override
			{
				return LocalRedirect(name ? name : "", replacement ? replacement : "");
			}
			Aurie::AurieStatus AddPostHook(const char* name, PostObserver fn, void* user) override
			{
				return LocalAddPostHook(name ? name : "", fn, user);
			}
			Aurie::AurieStatus RemovePostHook(const char* name, PostObserver fn, void* user) override
			{
				return LocalRemovePostHook(name ? name : "", fn, user);
			}
			Aurie::AurieStatus Replace(const char* name, Replacement fn, void* user) override
			{
				return LocalReplace(name ? name : "", fn, user);
			}
			Aurie::AurieStatus Unreplace(const char* name, Replacement fn, void* user) override
			{
				return LocalUnreplace(name ? name : "", fn, user);
			}
			Aurie::AurieStatus EnableCallCounting() override { return LocalEnableCallCounting(); }
			Aurie::AurieStatus ResetCallCounts() override { return LocalResetCallCounts(); }
			Aurie::AurieStatus VisitCallCounts(CallCountVisitor fn, void* user) override { return LocalVisitCallCounts(fn, user); }
			Aurie::AurieStatus ReplacementCount(const char* name, size_t& count) override { return LocalReplacementCount(name ? name : "", count); }
		};
		inline LocalHooks& Local() { static LocalHooks h; return h; }

		// The shared interface if it has post-hooks (1.1+), else nullptr.
		inline ScriptHooksInterface* SharedWithPostHooks()
		{
			State& s = S();
			return s.shared && s.sharedMinor >= 1 ? s.shared : nullptr;
		}

		// The shared interface if it has replacements (1.2+), else nullptr.
		inline ScriptHooksInterface* SharedWithReplace()
		{
			State& s = S();
			return s.shared && s.sharedMinor >= 2 ? s.shared : nullptr;
		}
		// The shared interface if it has call counting (1.3+), else nullptr.
		inline ScriptHooksInterface* SharedWithCallCounts()
		{
			State& s = S();
			return s.shared && s.sharedMinor >= 3 ? s.shared : nullptr;
		}
		// The shared interface if it reports replacement counts (1.4+), else nullptr.
		inline ScriptHooksInterface* SharedWithReplacementCount()
		{
			State& s = S();
			return s.shared && s.sharedMinor >= 4 ? s.shared : nullptr;
		}
	}

	inline Runner GetRunner() { return detail::S().runner; }

	// True when this plugin installed the hooks; false when it uses another plugin's.
	inline bool OwnsHooks() { return detail::S().shared == &detail::Local(); }

	inline Aurie::AurieStatus Init(Aurie::AurieModule* module, YYTKInterface* yytk)
	{
		detail::State& s = detail::S();
		if (s.shared)
			return Aurie::AURIE_SUCCESS;
		Aurie::AurieInterfaceBase* existing = nullptr;
		if (AurieSuccess(Aurie::ObGetInterface(InterfaceName, existing)) && existing)
		{
			s.shared = static_cast<ScriptHooksInterface*>(existing);
			short major = 0, minor = 0, patch = 0;
			s.shared->QueryVersion(major, minor, patch);
			s.sharedMinor = major == InterfaceMajor ? minor : 0;
			s.runner = s.shared->GetRunner();
			return Aurie::AURIE_SUCCESS;
		}
		RValue compiled;
		Aurie::AurieStatus st = yytk->CallBuiltinEx(compiled, "code_is_compiled", nullptr, nullptr, {});
		if (!AurieSuccess(st))
			return st;
		s.module = module;
		if (compiled.ToBoolean())
		{
			if (!yyc::Functions().Init(yytk))
				return Aurie::AURIE_OBJECT_NOT_FOUND;
			s.runner = Runner::YYC;
		}
		else
		{
			st = yyc::vm::Init(module, yytk);
			if (!AurieSuccess(st))
				return st;
			s.runner = Runner::VM;
		}
		s.shared = &detail::Local();
		s.sharedMinor = InterfaceMinor;
		Aurie::ObCreateInterface(module, s.shared, InterfaceName);
		return Aurie::AURIE_SUCCESS;
	}

	// Enables the one shared counter and snapshots it through the common interface. On YYC,
	// the fixed detour pool bounds how many named script counters can be active.
	inline Aurie::AurieStatus EnableCallCounting()
	{
		auto* h = detail::SharedWithCallCounts();
		return h ? h->EnableCallCounting() : Aurie::AURIE_NOT_IMPLEMENTED;
	}
	inline Aurie::AurieStatus ResetCallCounts()
	{
		auto* h = detail::SharedWithCallCounts();
		return h ? h->ResetCallCounts() : Aurie::AURIE_NOT_IMPLEMENTED;
	}
	inline Aurie::AurieStatus VisitCallCounts(CallCountVisitor fn, void* user = nullptr)
	{
		auto* h = detail::SharedWithCallCounts();
		return h ? h->VisitCallCounts(fn, user) : Aurie::AURIE_NOT_IMPLEMENTED;
	}

	// Live replacements of script `name` by every plugin (`count`). AURIE_NOT_IMPLEMENTED when
	// the shared hooks predate 1.4 (the count is then unknown), AURIE_OBJECT_NOT_FOUND for no
	// such script.
	inline Aurie::AurieStatus ReplacementCount(std::string_view name, size_t& count)
	{
		count = 0;
		if (!detail::S().shared)
			return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
		auto* h = detail::SharedWithReplacementCount();
		return h ? h->ReplacementCount(std::string(name).c_str(), count) : Aurie::AURIE_NOT_IMPLEMENTED;
	}

	// Calls `fn` before every call of `name`, or of every script when `name` is empty (VM only).
	inline Aurie::AurieStatus Observe(std::string_view name, Observer fn, void* user = nullptr)
	{
		auto* h = detail::S().shared;
		return h ? h->Observe(std::string(name).c_str(), fn, user) : Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
	}

	// Calls of `name` run `replacement` instead; an empty replacement removes the redirect.
	inline Aurie::AurieStatus Redirect(std::string_view name, std::string_view replacement)
	{
		auto* h = detail::S().shared;
		return h ? h->Redirect(std::string(name).c_str(), std::string(replacement).c_str())
			: Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
	}

	// Calls `fn(info, result, user)` each time `name` returns ("" = every script, VM only).
	// `result` is the value the caller will receive: read it, or assign to it to replace it.
	// `info` has self/other, the arguments (info.Arg(i)) and, on VM, the frame depth that the
	// matching Observe() call saw. Hooks run in registration order, VM observe-all hooks
	// first; each sees the value left by the one before. A redirected call fires the
	// replacement's post-hooks.
	//
	// VM notes: the result of `exit` / a body without `return` is `undefined` and can be
	// replaced too. Calls not made through the interpreter's frame push (object events,
	// scripts started from native code) are not seen, and frames discarded by a GML exception
	// fire nothing. The first post-hook installs three more detours (`ret`, `exit`,
	// VM_PopFrame); while no post-hook exists the cost is one empty-stack test per return.
	inline Aurie::AurieStatus AddPostHook(std::string_view name, PostObserver fn, void* user = nullptr)
	{
		if (!detail::S().shared)
			return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
		auto* h = detail::SharedWithPostHooks();
		return h ? h->AddPostHook(std::string(name).c_str(), fn, user) : Aurie::AURIE_NOT_IMPLEMENTED;
	}

	// Removes one AddPostHook registration with the same name, fn and user. Safe to call from
	// inside a post-hook (also the running one).
	inline Aurie::AurieStatus RemovePostHook(std::string_view name, PostObserver fn, void* user = nullptr)
	{
		if (!detail::S().shared)
			return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
		auto* h = detail::SharedWithPostHooks();
		return h ? h->RemovePostHook(std::string(name).c_str(), fn, user) : Aurie::AURIE_NOT_IMPLEMENTED;
	}

	// Runs `fn(call, result, user)` instead of the body of script `name` on every call. `fn`
	// returns true after setting `result` (it starts undefined) to handle the call, or false
	// to decline it (the next older replacement, then the body, runs). `call` has self/other
	// (a method's bound self) and the arguments (call.Arg(i)).
	//
	// Covers calls from bytecode and from native code on VM (script_execute, also called from
	// a plugin through CallBuiltin; built-ins calling methods; see the vm_hooks.hpp header)
	// and every call on YYC (entry detour). YYToolkit's CallGameScript is YYC-only.
	// See "Replacement rules" at the top of this file for ordering and several mods. Against a
	// shared interface older than 1.2 this returns AURIE_NOT_IMPLEMENTED.
	inline Aurie::AurieStatus Replace(std::string_view name, Replacement fn, void* user = nullptr)
	{
		if (!detail::S().shared)
			return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
		auto* h = detail::SharedWithReplace();
		return h ? h->Replace(std::string(name).c_str(), fn, user) : Aurie::AURIE_NOT_IMPLEMENTED;
	}

	// Removes one Replace registration with the same name, fn and user; the script's body (or
	// the next older replacement) runs again from the next call. Safe from inside a
	// replacement.
	inline Aurie::AurieStatus Unreplace(std::string_view name, Replacement fn, void* user = nullptr)
	{
		if (!detail::S().shared)
			return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
		auto* h = detail::SharedWithReplace();
		return h ? h->Unreplace(std::string(name).c_str(), fn, user) : Aurie::AURIE_NOT_IMPLEMENTED;
	}

	// Convenience form: a callable that always handles the call and returns the result.
	//
	//   auto* h = gm::ReplaceWith("get_version", [](const gm::ScriptCall&) { return RValue("v1"); });
	//   ...
	//   gm::Unreplace(h);   // restores the body and frees the handle
	//
	// The handle owns the callable and lives in the calling plugin. nullptr on failure
	// (`status` gets the reason).
	struct ReplaceHandle
	{
		std::string name;
		std::function<RValue(const ScriptCall&)> fn;
		static bool Call(const ScriptCall& call, RValue& result, void* user)
		{
			result = static_cast<ReplaceHandle*>(user)->fn(call);
			return true;
		}
	};
	inline ReplaceHandle* ReplaceWith(std::string_view name, std::function<RValue(const ScriptCall&)> fn,
		Aurie::AurieStatus* status = nullptr)
	{
		auto* h = new ReplaceHandle{ std::string(name), std::move(fn) };
		Aurie::AurieStatus st = h->fn ? gm::Replace(h->name, &ReplaceHandle::Call, h) : Aurie::AURIE_INVALID_PARAMETER;
		if (status)
			*status = st;
		if (AurieSuccess(st))
			return h;
		delete h;
		return nullptr;
	}
	// Removes a ReplaceWith replacement and frees its handle. Not from inside that same
	// replacement (it would free the callable while it runs); self-removal needs the
	// function-pointer Replace/Unreplace pair.
	inline Aurie::AurieStatus Unreplace(ReplaceHandle*& h)
	{
		if (!h)
			return Aurie::AURIE_INVALID_PARAMETER;
		Aurie::AurieStatus st = gm::Unreplace(h->name, &ReplaceHandle::Call, h);
		if (AurieSuccess(st))
		{
			delete h;
			h = nullptr;
		}
		return st;
	}
}
