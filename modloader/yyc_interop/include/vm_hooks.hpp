// vm_hooks.hpp - observe and redirect GML script calls by name on VM (bytecode) runners.
//
// On a VM runner a script-to-script call does not go through Code_Execute: the interpreter's
// call handler (DoCall) pushes a new frame with an internal routine and keeps running in the
// same interpreter loop. Every bytecode script call - `call.i`, method calls, `script_execute`
// - reaches that routine with the callee's CScript*:
//
//   RValue* VM_PushFrame(CScript* script, int argc, RValue* sp, VMExec* vm, YYObjectBase* locals);
//
// One inline hook on it gives per-script observers and redirects. The routine is located at
// run time from the debug-trace string it alone references ("script call = %s\n"), not from
// a fixed address. The same routine exists in YYC runners (the VM is linked there too), but
// compiled YYC scripts never reach it; use yyc_interop.hpp's Hook() there.
//
// Observers run before the callee starts. The callee then runs later in the same interpreter
// loop, so its end is seen elsewhere: AddPostHook() detours the interpreter's `ret` and `exit`
// opcode handlers and the frame-pop routine (RE/10_vm_and_scripts.md, "Return / frame-pop
// path"). Post-hooks see the return value and may replace it. A redirect swaps which script
// runs, so it cannot change arguments; a post-hook on the replacement can change the result.
//
// Frame pairing: when a called script has post-hooks, the VM_PushFrame hook pushes a record
// {VMExec*, depth, CCode*} onto a side stack, and the `ret`/`exit` detours pop the record for
// the same (VMExec*, depth). Frames discarded by an exception unwind never reach `ret`/`exit`;
// the VM_PopFrame detour drops their records without calling any post-hook. With no post-hooks
// registered nothing is pushed, and the three detours only test that the side stack is empty.
//
// Native replacement (Replace): a C++ function runs instead of a script's bytecode.
//   - Bytecode callers (call.i, method calls, script_execute from bytecode): VM_PushFrame
//     builds the callee's frame as usual, then the hook points the VMExec at a one-instruction
//     stub (`ret.v`, dispatched to the ret handler) instead of the callee's bytecode. DoCall
//     finishes normally (a method call writes its bound self after the push), the loop runs
//     the stub, and the `ret` detour calls the replacement with the frame's self/other/args,
//     pushes its result and lets the original `ret` pop the frame. The frame record, locals
//     and arguments are created and freed by the runner's own code, exactly as for a body
//     that is a single `return <value>;`, so the VM stack stays balanced.
//     If every replacement declines, the detour restores the fields VM_PushFrame had set and
//     the loop continues into the real bytecode.
//   - Native callers (script_execute from a built-in or from a plugin through CallBuiltin,
//     method calls made by built-ins, ...) enter through VM::Exec(CCode*, self, other, result,
//     locals, argc, args, ...). Its detour runs the replacement and writes the result slot
//     instead of entering the interpreter. VM::Exec is located as the only function
//     referencing "script = %s\n". (YYToolkit's CallGameScript calls the YYC function
//     pointer and does not reach VM scripts.)
//
// Header-only. Call vm::Init() once from the game thread (e.g. the first EVENT_FRAME).
// Observe/Redirect/AddPostHook/RemovePostHook/Replace/Unreplace must also be called from the
// game thread.
#pragma once
#include <YYToolkit/YYTK_Shared.hpp>
#include <image_scan.hpp>
#include <windows.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace yyc::vm
{
	using namespace YYTK;

	struct CallInfo
	{
		CScript* script;      // callee (after any redirect)
		const char* name;     // callee name as the runner stores it, e.g. "gml_Script_scr_foo"
		CInstance* self;      // caller's self/other; the callee runs with the same pair
		CInstance* other;
		int argc;
		int depth = 0;        // VM: the callee's frame depth in its VMExec (1 = called from the
		                      // code the interpreter was entered with); the matching
		                      // ReturnInfo has the same depth. 0 on YYC.
	};
	using Observer = void (*)(const CallInfo& call, void* user);

	// One call of a script with its arguments: what a replacement (Replace) and a post-hook
	// (AddPostHook) see.
	struct ScriptCall
	{
		CScript* script;      // VM: the script that runs (after any redirect); nullptr on YYC
		const char* name;     // e.g. "gml_Script_scr_foo"
		CInstance* self;      // the callee's self/other (for a method: its bound self)
		CInstance* other;
		int argc;             // arguments the caller passed
		RValue* args;         // VM: the callee's argument array (argc entries); nullptr on YYC
		RValue** argv;        // YYC: the argument pointer array; nullptr on VM
		int depth;            // VM: same value as the CallInfo of this call (0 = entered from
		                      // native code); 0 on YYC
		void* vm = nullptr;   // VM: the VMExec running the call; nullptr when entered from
		                      // native code and on YYC. For diagnostics (StackInUse).

		// Argument i as the callee sees it now (it may have assigned to its arguments), or
		// nullptr if out of range.
		RValue* Arg(int i) const
		{
			if (i < 0 || i >= argc)
				return nullptr;
			return args ? &args[i] : argv ? argv[i] : nullptr;
		}
	};
	// Runs after the callee's body, before the caller sees the result. `result` is the value
	// the caller receives; assigning to it (RValue::operator=) replaces it.
	using PostObserver = void (*)(const ScriptCall& call, RValue& result, void* user);
	using ReturnInfo = ScriptCall;
	// Runs instead of the script's body. Return true and set `result` (it starts undefined) to
	// handle the call; return false to decline it: the next older replacement runs, and when
	// all decline, the script's own body. A declining replacement's `result` is discarded.
	using Replacement = bool (*)(const ScriptCall& call, RValue& result, void* user);

	namespace detail
	{
		// VMExec fields read here. VMExec is internal to the runner and not in YYToolkit; these
		// offsets come from DoCall in DELTARUNE (GM 2024.x) and are the ones DoCall itself uses
		// for its own gml_method(self, other, ...) call.
		constexpr size_t VMExec_Self = 0x28, VMExec_Other = 0x30;
		// Return path (RE/10_vm_and_scripts.md, "VMExec fields used on this path").
		constexpr size_t VMExec_Prev = 0x08, VMExec_Code = 0x38, VMExec_Argc = 0x48,
			VMExec_Frame = 0x58, VMExec_Depth = 0x94;
		// Fields VM_PushFrame points at the callee's code; a replaced call swaps them for a stub.
		constexpr size_t VMExec_StackBase = 0x10, VMExec_Bytecode = 0x50, VMExec_StackSize = 0x88,
			VMExec_Pc = 0x8C, VMExec_HandlerIndex = 0x90, VMExec_CodeLength = 0x98,
			VMExec_Handlers = 0xA0, VMExec_PcToIndex = 0xA8;
		constexpr size_t Frame_Args = 0x78;        // callee's argument 0, relative to vm->frame
		constexpr uint32_t RetTypeVariable = 5;    // ret.v, the only ret type GM 2.3+ emits
		constexpr uint32_t OpRetV = 0x9C050000;    // ret.v, the stub's only instruction

		using PFN_PushFrame = RValue* (*)(CScript*, int, RValue*, void*, void*);
		// Opcode handler: new sp = handler(instruction, sp, operands, vm).
		using PFN_Handler = RValue* (*)(uint32_t, RValue*, uint32_t*, void*);
		using PFN_PopFrame = void* (*)(void*, void*);
		// VM::Exec(CCode*, self, other, result, locals, argc, args, ...): the native -> VM
		// boundary. DELTARUNE passes 9 arguments; the last two are passed through untouched.
		using PFN_Exec = void* (*)(void*, CInstance*, CInstance*, RValue*, void*, int, RValue*, void*, void*);

		// Hook list (post-hooks, replacements). Removal while hooks fire nulls the entry; it is
		// erased afterwards.
		template <class Fn>
		struct HookList
		{
			std::vector<std::pair<Fn, void*>> items;
			size_t live = 0;
			bool empty() const { return live == 0; }
		};
		using PostList = HookList<PostObserver>;

		struct Watch
		{
			std::vector<std::pair<Observer, void*>> observers;
			CScript* redirect = nullptr;
			PostList post;
			HookList<Replacement> replace;
		};

		// Side-stack record of one pending call of a post-hooked or replaced script.
		struct Frame
		{
			void* vm;
			int depth;          // vm->depth while the callee runs
			int argc;           // arguments the caller passed
			void* code;         // CCode* the frame runs; checked against vm->code at return
			CScript* script;
			Watch* watch;       // nullptr if only observe-all post-hooks apply
			bool post = true;   // post-hooks apply
			bool stub = false;  // replaced: the VMExec runs the stub; saved* restore the body
			int savedPc = 0, savedIndex = 0, savedLength = 0;
			void *savedBytecode = nullptr, *savedHandlers = nullptr, *savedPcToIndex = nullptr;
		};

		struct State
		{
			PFN_PushFrame original = nullptr;
			void* target = nullptr;
			Aurie::AurieModule* module = nullptr;
			std::unordered_map<std::string, CScript*> byName;
			std::unordered_map<CScript*, Watch> watches;   // node-based: Watch* stay valid
			std::vector<std::pair<Observer, void*>> all;   // observers of every call

			// Return path, installed by the first AddPostHook.
			PFN_Handler ret = nullptr, exit = nullptr;
			PFN_PopFrame pop = nullptr;
			void *retTarget = nullptr, *exitTarget = nullptr, *popTarget = nullptr;
			Aurie::AurieStatus returnHooks = Aurie::AURIE_SUCCESS;
			bool returnHooksTried = false;
			PostList postAll;                 // post-hooks of every script
			size_t postCount = 0;             // live post-hooks in total
			std::vector<Frame> frames;        // side stack
			int firing = 0;                   // hook lists being iterated
			bool dirty = false;               // nulled entries waiting to be erased
			uint64_t paired = 0, dropped = 0, stale = 0;

			// Replacement, installed by the first Replace.
			PFN_Exec exec = nullptr;
			void* execTarget = nullptr;
			Aurie::AurieStatus replaceHooks = Aurie::AURIE_SUCCESS;
			bool replaceHooksTried = false;
			size_t replaceCount = 0;                           // live replacements in total
			std::unordered_map<void*, CScript*> replacedCode;  // CCode* -> replaced script
			uint32_t stubCode[1] = { OpRetV };
			void* stubHandlers[1] = { nullptr };               // the ret handler (detoured)
			int32_t stubPcToIndex[1] = { 0 };
			uint64_t replacedBytecode = 0, replacedNative = 0, declined = 0, orphanStubs = 0;
		};
		inline State& S() { static State s; return s; }

		template <class T> inline T& Field(void* vm, size_t off) { return *(T*)((uint8_t*)vm + off); }
		inline int Depth(void* vm) { return Field<int>(vm, VMExec_Depth); }

		// String-xref finder shared with ModHost (modloader/include/image_scan.hpp).
		using modloader::image::FunctionReferencing;

		// VM::Exec(CCode*, self, other, RValue* result, locals, argc, RValue* args, int, void*):
		// the native -> VM entry, the only function referencing "script = %s\n". Present on YYC
		// runners too (their embedded VM). It copies `args` onto its own VM stack, pads them to
		// the code's argument count and copies them back when the code returns.
		inline PFN_Exec FindExec() { return reinterpret_cast<PFN_Exec>(FunctionReferencing("script = %s\n")); }

		// Points a freshly pushed frame at the stub, saving what VM_PushFrame set.
		inline void EnterStub(Frame& f, void* vm)
		{
			State& s = S();
			f.stub = true;
			f.savedBytecode = Field<void*>(vm, VMExec_Bytecode);
			f.savedHandlers = Field<void*>(vm, VMExec_Handlers);
			f.savedPcToIndex = Field<void*>(vm, VMExec_PcToIndex);
			f.savedPc = Field<int>(vm, VMExec_Pc);
			f.savedIndex = Field<int>(vm, VMExec_HandlerIndex);
			f.savedLength = Field<int>(vm, VMExec_CodeLength);
			Field<void*>(vm, VMExec_Bytecode) = s.stubCode;
			Field<void*>(vm, VMExec_Handlers) = s.stubHandlers;
			Field<void*>(vm, VMExec_PcToIndex) = s.stubPcToIndex;
			Field<int>(vm, VMExec_Pc) = 0;
			Field<int>(vm, VMExec_HandlerIndex) = 0;
			Field<int>(vm, VMExec_CodeLength) = (int)sizeof(s.stubCode);
		}

		// Undoes EnterStub: the loop continues at the callee's first instruction.
		inline void LeaveStub(const Frame& f, void* vm)
		{
			Field<void*>(vm, VMExec_Bytecode) = f.savedBytecode;
			Field<void*>(vm, VMExec_Handlers) = f.savedHandlers;
			Field<void*>(vm, VMExec_PcToIndex) = f.savedPcToIndex;
			Field<int>(vm, VMExec_Pc) = f.savedPc;
			Field<int>(vm, VMExec_HandlerIndex) = f.savedIndex;
			Field<int>(vm, VMExec_CodeLength) = f.savedLength;
		}

		inline RValue* HkPushFrame(CScript* script, int argc, RValue* sp, void* vm, void* locals)
		{
			State& s = S();
			if (script && vm)
			{
				// Observers belong to the script that actually runs, as on YYC, where a redirect
				// jumps straight into the replacement's (possibly observed) entry.
				auto it = s.watches.find(script);
				if (it != s.watches.end() && it->second.redirect)
				{
					script = it->second.redirect;
					it = s.watches.find(script);
				}
				Watch* w = it != s.watches.end() ? &it->second : nullptr;
				if (!s.all.empty() || w)
				{
					CallInfo call{ script, script->m_Name, Field<CInstance*>(vm, VMExec_Self),
						Field<CInstance*>(vm, VMExec_Other), argc, Depth(vm) + 1 };
					for (auto& [fn, user] : s.all)
						fn(call, user);
					if (w)
						for (auto& [fn, user] : w->observers)
							fn(call, user);
				}
				bool replace = w && !w->replace.empty();
				bool post = s.postCount && (!s.postAll.empty() || (w && !w->post.empty()));
				if (replace || post)
				{
					int before = Depth(vm);
					RValue* frame = s.original(script, argc, sp, vm, locals);
					// Recorded after the push, so a push that throws leaves no record.
					Frame f{ vm, Depth(vm), argc, script->m_Code, script,
						w && !w->post.empty() ? w : nullptr, post };
					// The stub needs a frame the push built for bytecode (not the native-code
					// branch VM_PushFrame takes for scripts without a VMBuffer).
					if (replace && Depth(vm) == before + 1 && Field<void*>(vm, VMExec_Code) == script->m_Code)
					{
						f.watch = w;
						EnterStub(f, vm);
					}
					if (f.post || f.stub)
						s.frames.push_back(f);
					return frame;
				}
			}
			return s.original(script, argc, sp, vm, locals);
		}

		// True if `vm` is `cur` or one of the VMExecs enclosing it (i.e. still running).
		inline bool InChain(void* cur, void* vm)
		{
			for (int i = 0; cur && i < 256; i++, cur = Field<void*>(cur, VMExec_Prev))
				if (cur == vm)
					return true;
			return false;
		}

		// Takes the side-stack record of the frame (vm, depth) that is returning. Records above
		// it are stale (frames whose pop the hooks did not see, e.g. a nested VMExec that ended
		// abnormally) and are discarded without firing.
		inline bool TakeFrame(void* vm, int depth, Frame& out)
		{
			State& s = S();
			auto& v = s.frames;
			while (!v.empty())
			{
				Frame& f = v.back();
				bool dead = f.vm == vm ? f.depth > depth : !InChain(vm, f.vm);
				if (!dead)
					break;
				v.pop_back();
				s.stale++;
			}
			if (v.empty() || v.back().vm != vm || v.back().depth != depth)
				return false;
			out = v.back();
			v.pop_back();
			if (out.code != Field<void*>(vm, VMExec_Code))
			{
				s.stale++;
				return false;
			}
			s.paired++;
			return true;
		}

		// Marks hook lists as being iterated; the last one out erases removed entries. RAII, so
		// a hook that throws (a GML error raised inside it) does not leave the lists frozen.
		struct Firing
		{
			Firing() { S().firing++; }
			~Firing()
			{
				State& s = S();
				if (--s.firing != 0 || !s.dirty)
					return;
				s.dirty = false;
				auto compact = [](auto& l) {
					std::erase_if(l.items, [](const auto& p) { return p.first == nullptr; });
				};
				compact(s.postAll);
				for (auto& [script, w] : s.watches)
				{
					compact(w.post);
					compact(w.replace);
				}
			}
			Firing(const Firing&) = delete;
			Firing& operator=(const Firing&) = delete;
		};

		inline void Fire(PostList& list, const ScriptCall& info, RValue& result)
		{
			Firing guard;
			// Index loop over the live size: a hook may add or remove hooks while it runs.
			for (size_t i = 0; i < list.items.size(); i++)
			{
				auto [fn, user] = list.items[i];
				if (fn)
					fn(info, result, user);
			}
		}

		// Newest replacement first; true if one handled the call (`result` is then its value).
		// Replacements added while this runs are not asked for this call.
		inline bool RunReplacements(HookList<Replacement>& list, const ScriptCall& call, RValue& result)
		{
			Firing guard;
			for (size_t i = list.items.size(); i-- > 0;)
			{
				auto [fn, user] = list.items[i];
				if (!fn)
					continue;
				if (fn(call, result, user))
					return true;
				if (result.m_Kind != VALUE_UNDEFINED)
					result = RValue();
			}
			return false;
		}

		// Moves `value` into `slot`, which holds no owned value (a blank VM stack slot, or a
		// result slot the runner itself overwrites without freeing), and leaves `value`
		// undefined.
		inline void MoveInto(RValue* slot, RValue& value)
		{
			static_assert(sizeof(RValue) == 16);
			memcpy((void*)slot, (const void*)&value, sizeof(RValue));
			value.m_Pointer = nullptr;
			value.m_Flags = 0;
			value.m_Kind = VALUE_UNDEFINED;
		}

		// Removes one (fn, user) registration from `list`; safe while hooks fire.
		template <class Fn>
		inline bool RemoveFrom(HookList<Fn>& list, Fn fn, void* user)
		{
			State& s = S();
			for (size_t i = 0; i < list.items.size(); i++)
			{
				auto& item = list.items[i];
				if (item.first != fn || item.second != user)
					continue;
				if (s.firing)
				{
					item.first = nullptr;
					s.dirty = true;
				}
				else
					list.items.erase(list.items.begin() + i);
				list.live--;
				return true;
			}
			return false;
		}

		// The call a frame record describes, read from the live frame.
		inline ScriptCall CallOf(const Frame& f, void* vm)
		{
			int argc = (std::min)(f.argc, Field<int>(vm, VMExec_Argc));
			return { f.script, f.script->m_Name, Field<CInstance*>(vm, VMExec_Self),
				Field<CInstance*>(vm, VMExec_Other), argc,
				(RValue*)(Field<uint8_t*>(vm, VMExec_Frame) + Frame_Args), nullptr, f.depth, vm };
		}

		inline void RunPostHooks(const ScriptCall& info, Watch* watch, RValue& result)
		{
			State& s = S();
			if (!s.postAll.empty())
				Fire(s.postAll, info, result);
			if (watch && !watch->post.empty())
				Fire(watch->post, info, result);
		}
		inline void RunPostHooks(const Frame& f, void* vm, RValue& result)
		{
			RunPostHooks(CallOf(f, vm), f.watch, result);
		}

		// The stub's `ret`: runs the replacements of the frame on top. Handled: pushes the result
		// and pops the frame with the original `ret`. All declined: restores the callee's
		// bytecode and returns `sp` unchanged, so the loop runs the body as if nothing happened.
		inline RValue* StubRet(uint32_t instr, RValue* sp, uint32_t* ops, void* vm)
		{
			State& s = S();
			int depth = Depth(vm);
			Frame f;
			bool have = depth > 0 && !s.frames.empty() && s.frames.back().vm == vm &&
				s.frames.back().depth == depth && s.frames.back().stub;
			RValue result;
			if (!have)
			{
				// No record (cannot happen unless a record was discarded as stale): return
				// undefined so that the frame still pops and the stack stays balanced.
				s.orphanStubs++;
				MoveInto(sp - 1, result);
				return s.ret(instr, sp - 1, ops, vm);
			}
			f = s.frames.back();
			s.frames.pop_back();   // before the replacements, which may run nested GML
			ScriptCall call = CallOf(f, vm);
			if (!RunReplacements(f.watch->replace, call, result))
			{
				s.declined++;
				LeaveStub(f, vm);
				if (f.post)
				{
					f.stub = false;   // pairs with the body's ret/exit
					s.frames.push_back(f);
				}
				return sp;
			}
			s.replacedBytecode++;
			s.paired += f.post;
			if (f.post)
				RunPostHooks(call, f.watch, result);
			MoveInto(sp - 1, result);   // the free slot below the frame: the callee's push
			return s.ret(instr, sp - 1, ops, vm);
		}

		// Native entry (VM::Exec). A replaced script runs its replacements here; the caller
		// gets the value in its result slot and the interpreter is not entered.
		inline void* HkExec(void* code, CInstance* self, CInstance* other, RValue* result,
			void* locals, int argc, RValue* args, void* a8, void* a9)
		{
			State& s = S();
			if (s.replaceCount && code)
			{
				auto it = s.replacedCode.find(code);
				if (it != s.replacedCode.end())
				{
					CScript* script = it->second;
					Watch& w = s.watches[script];
					CallInfo pre{ script, script->m_Name, self, other, argc, 0 };
					for (auto& [fn, user] : s.all)
						fn(pre, user);
					for (auto& [fn, user] : w.observers)
						fn(pre, user);
					ScriptCall call{ script, script->m_Name, self, other, argc, args, nullptr, 0, nullptr };
					RValue value;
					if (RunReplacements(w.replace, call, value))
					{
						s.replacedNative++;
						if (s.postCount)
							RunPostHooks(call, &w, value);
						if (result)
							MoveInto(result, value);
						return result;
					}
					s.declined++;
				}
			}
			return s.exec(code, self, other, result, locals, argc, args, a8, a9);
		}

		// `ret`: the return value is the top of the stack; the original moves it into the
		// caller's stack. The hooks edit it in place before the pop, while the callee's
		// self/other/arguments are still live.
		inline RValue* HkRet(uint32_t instr, RValue* sp, uint32_t* ops, void* vm)
		{
			State& s = S();
			if (Field<void*>(vm, VMExec_Bytecode) == s.stubCode)
				return StubRet(instr, sp, ops, vm);
			if (s.frames.empty())
				return s.ret(instr, sp, ops, vm);
			int depth = Depth(vm);
			Frame f;
			if (depth > 0 && TakeFrame(vm, depth, f) && ((instr >> 16) & 0xFF) == RetTypeVariable)
				RunPostHooks(f, vm, *sp);
			return s.ret(instr, sp, ops, vm);
		}

		// `exit` (also the implicit end of every body): the caller receives `undefined`. The
		// hooks run before the pop on a temporary; a replacement is moved into the caller's slot,
		// which the original returns, afterwards.
		inline RValue* HkExit(uint32_t instr, RValue* sp, uint32_t* ops, void* vm)
		{
			State& s = S();
			if (s.frames.empty())
				return s.exit(instr, sp, ops, vm);
			int depth = Depth(vm);
			Frame f;
			if (depth <= 0 || !TakeFrame(vm, depth, f))
				return s.exit(instr, sp, ops, vm);
			RValue result;
			RunPostHooks(f, vm, result);
			RValue* out = s.exit(instr, sp, ops, vm);
			if (result.m_Kind != VALUE_UNDEFINED && out)
			{
				static_assert(sizeof(RValue) == 16);
				memcpy((void*)out, (const void*)&result, sizeof(RValue));   // *out held undefined
				result.m_Pointer = nullptr;
				result.m_Flags = 0;
				result.m_Kind = VALUE_UNDEFINED;
			}
			return out;
		}

		// Shared frame pop: exception unwinding, `exit` (whose detour already took the record)
		// and the loop-end fallback. Records of frames popped here are dropped without firing.
		inline void* HkPopFrame(void* a, void* vm)
		{
			State& s = S();
			if (!s.frames.empty() && vm)
			{
				int depth = Depth(vm);
				while (!s.frames.empty() && s.frames.back().vm == vm && s.frames.back().depth >= depth)
				{
					s.frames.pop_back();
					s.dropped++;
				}
			}
			return s.pop(a, vm);
		}

		// The opcode handler table: the one 8-aligned run of 32 qwords in .data that all point
		// into .text and whose entry 0x19 is DoCall.
		inline void** FindHandlerTable(void* doCall)
		{
			uint8_t *dlo, *dhi, *tlo, *thi;
			if (!modloader::image::Section(".data", dlo, dhi) ||
				!modloader::image::Section(".text", tlo, thi))
				return nullptr;
			void** found = nullptr;
			for (auto p = (void**)(((uintptr_t)dlo + 7) & ~(uintptr_t)7); (uint8_t*)(p + 32) <= dhi; p++)
			{
				if (p[0x19] != doCall)
					continue;
				bool ok = true;
				for (int i = 0; i < 32 && ok; i++)
					ok = (uint8_t*)p[i] >= tlo && (uint8_t*)p[i] < thi;
				if (!ok)
					continue;
				if (found)
					return nullptr;   // ambiguous
				found = p;
			}
			return found;
		}

		// True if the first bytes of `fn` read VMExec+depth (disp32 0x94), the layout this
		// file assumes.
		inline bool ReadsDepth(const void* fn)
		{
			auto b = (const uint8_t*)fn;
			for (int i = 0; i + 4 <= 32; i++)
				if (b[i] == 0x94 && !b[i + 1] && !b[i + 2] && !b[i + 3])
					return true;
			return false;
		}

		// VM_PopFrame: the first direct call in the `exit` handler.
		inline void* FindPopFrame(const void* exitHandler)
		{
			auto b = (const uint8_t*)exitHandler;
			for (int i = 0; i < 48; i++)
				if (b[i] == 0xE8)
				{
					void* t = (void*)(b + i + 5 + *(const int32_t*)(b + i + 1));
					return modloader::image::FunctionStart((const uint8_t*)t) == t ? t : nullptr;
				}
			return nullptr;
		}

		// Locates and detours `ret`, `exit` and VM_PopFrame. Runs once.
		inline Aurie::AurieStatus InstallReturnHooks()
		{
			State& s = S();
			if (s.returnHooksTried)
				return s.returnHooks;
			s.returnHooksTried = true;
			s.returnHooks = Aurie::AURIE_OBJECT_NOT_FOUND;
			void* doCall = modloader::image::FunctionReferencing("DoCall :: Execution Engine type error");
			void** table = doCall ? FindHandlerTable(doCall) : nullptr;
			if (!table)
				return s.returnHooks;
			s.retTarget = table[0x1C];
			s.exitTarget = table[0x1D];
			s.popTarget = FindPopFrame(s.exitTarget);
			if (!s.popTarget || !ReadsDepth(s.retTarget) || !ReadsDepth(s.exitTarget))
				return s.returnHooks = Aurie::AURIE_MODULE_INTERNAL_ERROR;
			s.frames.reserve(256);
			PVOID tramp = nullptr;
			Aurie::AurieStatus st = Aurie::MmCreateHook(s.module, "VM_PopFrame", s.popTarget,
				reinterpret_cast<PVOID>(&HkPopFrame), &tramp);
			if (!AurieSuccess(st))
				return s.returnHooks = st;
			s.pop = reinterpret_cast<PFN_PopFrame>(tramp);
			st = Aurie::MmCreateHook(s.module, "VM_OpExit", s.exitTarget,
				reinterpret_cast<PVOID>(&HkExit), &tramp);
			if (!AurieSuccess(st))
				return s.returnHooks = st;
			s.exit = reinterpret_cast<PFN_Handler>(tramp);
			st = Aurie::MmCreateHook(s.module, "VM_OpRet", s.retTarget,
				reinterpret_cast<PVOID>(&HkRet), &tramp);
			if (!AurieSuccess(st))
				return s.returnHooks = st;
			s.ret = reinterpret_cast<PFN_Handler>(tramp);
			return s.returnHooks = Aurie::AURIE_SUCCESS;
		}

		// True if `fn`'s first `len` bytes store a register to [reg+disp] (`89 /r`, disp8 or
		// disp32): checks that VM_PushFrame writes the VMExec fields EnterStub swaps.
		inline bool StoresDisp(const void* fn, size_t len, uint32_t disp)
		{
			auto b = (const uint8_t*)fn;
			const bool short_ = disp < 0x80;
			for (size_t i = 0; i + 6 <= len; i++)
			{
				if (b[i] != 0x89 || (b[i + 1] & 7) == 4)
					continue;
				uint8_t mod = b[i + 1] & 0xC0;
				if (short_ ? mod == 0x40 && b[i + 2] == disp : mod == 0x80 && !memcmp(b + i + 2, &disp, 4))
					return true;
			}
			return false;
		}

		// Return-path detours plus the VM::Exec detour. Runs once.
		inline Aurie::AurieStatus InstallReplaceHooks()
		{
			State& s = S();
			if (s.replaceHooksTried)
				return s.replaceHooks;
			Aurie::AurieStatus st = InstallReturnHooks();
			if (!AurieSuccess(st))
				return st;   // not marked tried: InstallReturnHooks caches its own result
			s.replaceHooksTried = true;
			for (size_t off : { VMExec_Bytecode, VMExec_Pc, VMExec_HandlerIndex, VMExec_CodeLength,
				VMExec_Handlers, VMExec_PcToIndex })
				if (!StoresDisp(s.target, 0x400, (uint32_t)off))
					return s.replaceHooks = Aurie::AURIE_MODULE_INTERNAL_ERROR;
			s.execTarget = reinterpret_cast<void*>(FindExec());
			if (!s.execTarget)
				return s.replaceHooks = Aurie::AURIE_OBJECT_NOT_FOUND;
			s.stubHandlers[0] = s.retTarget;   // its detour (HkRet) dispatches to StubRet
			PVOID tramp = nullptr;
			st = Aurie::MmCreateHook(s.module, "VM_Exec", s.execTarget,
				reinterpret_cast<PVOID>(&HkExec), &tramp);
			if (!AurieSuccess(st))
				return s.replaceHooks = st;
			s.exec = reinterpret_cast<PFN_Exec>(tramp);
			return s.replaceHooks = Aurie::AURIE_SUCCESS;
		}

		// Warning sink of the process-wide hook set: OutputDebugString, and a line appended to
		// <exe dir>\mods\data\GmScriptHooks\logs\GmScriptHooks.log (docs/mod_storage.md).
		inline void Warn(const char* fmt, ...)
		{
			char line[1024];
			va_list ap;
			va_start(ap, fmt);
			int n = vsnprintf(line, sizeof(line) - 3, fmt, ap);
			va_end(ap);
			if (n < 0)
				return;
			n = (std::min)(n, (int)sizeof(line) - 4);
			line[n++] = '\r';
			line[n++] = '\n';
			line[n] = 0;
			OutputDebugStringA(line);
			wchar_t path[MAX_PATH + 64];
			DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
			if (!len || len >= MAX_PATH)
				return;
			while (len && path[len - 1] != L'\\')
				len--;
			path[len] = 0;
			for (const wchar_t* part : { L"mods", L"\\data", L"\\GmScriptHooks", L"\\logs" })
			{
				wcscat_s(path, part);
				CreateDirectoryW(path, nullptr);
			}
			wcscat_s(path, L"\\GmScriptHooks.log");
			HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
				OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (f == INVALID_HANDLE_VALUE)
				return;
			DWORD written = 0;
			WriteFile(f, line, (DWORD)n, &written, nullptr);
			CloseHandle(f);
		}
	}

	// Finds the frame-push routine, builds the name table from YYToolkit's script list and
	// installs the hook. Safe to call again after success.
	inline Aurie::AurieStatus Init(Aurie::AurieModule* module, YYTKInterface* yytk)
	{
		detail::State& s = detail::S();
		if (s.original)
			return Aurie::AURIE_SUCCESS;
		CScript* script = nullptr;
		for (int i = 0; AurieSuccess(yytk->GetScriptData(i, script)); i++)
			if (script && script->m_Name)
				s.byName.emplace(script->m_Name, script);
		if (s.byName.empty())
			return Aurie::AURIE_OBJECT_NOT_FOUND;
		s.module = module;
		s.target = detail::FunctionReferencing("script call = %s\n");
		if (!s.target)
			return Aurie::AURIE_MODULE_INTERNAL_ERROR;
		PVOID trampoline = nullptr;
		Aurie::AurieStatus st = Aurie::MmCreateHook(module, "VM_PushFrame", s.target,
			reinterpret_cast<PVOID>(&detail::HkPushFrame), &trampoline);
		if (AurieSuccess(st))
			s.original = reinterpret_cast<detail::PFN_PushFrame>(trampoline);
		return st;
	}

	inline void* PushFrameAddress() { return detail::S().target; }
	inline size_t ScriptCount() { return detail::S().byName.size(); }

	// Accepts "gml_Script_foo" or a bare "foo". A bare name means the function: in GM 2.3+ a
	// script file foo.gml that defines function foo() has two CScripts, "foo" (the file's
	// top-level code, run once at game start) and "gml_Script_foo" (the function every call
	// reaches), so "gml_Script_" + name is tried first. Exact runner names ("foo" for the
	// file's code) still work when no such function exists.
	inline CScript* Find(std::string_view name)
	{
		auto& m = detail::S().byName;
		auto it = m.end();
		if (name.substr(0, 4) != "gml_")
			it = m.find("gml_Script_" + std::string(name));
		if (it == m.end())
			it = m.find(std::string(name));
		return it == m.end() ? nullptr : it->second;
	}

	template <class Fn>
	inline void ForEach(Fn&& fn)
	{
		for (const auto& [name, script] : detail::S().byName)
			fn(name, script);
	}

	// Calls `fn` before every call of `name`, or of every script when `name` is empty.
	inline Aurie::AurieStatus Observe(std::string_view name, Observer fn, void* user = nullptr)
	{
		if (!fn)
			return Aurie::AURIE_INVALID_PARAMETER;
		if (name.empty())
		{
			detail::S().all.emplace_back(fn, user);
			return Aurie::AURIE_SUCCESS;
		}
		CScript* script = Find(name);
		if (!script)
			return Aurie::AURIE_OBJECT_NOT_FOUND;
		detail::S().watches[script].observers.emplace_back(fn, user);
		return Aurie::AURIE_SUCCESS;
	}

	// Runs `replacement` whenever `name` is called (same arguments, self and other).
	// Observers of `replacement` then fire; observers of `name` do not. Redirects are not
	// chained. An empty replacement removes the redirect. Redirecting an already redirected
	// script to another target replaces the old redirect (last registration wins) and logs a
	// warning.
	inline Aurie::AurieStatus Redirect(std::string_view name, std::string_view replacement)
	{
		CScript* script = Find(name);
		CScript* with = replacement.empty() ? nullptr : Find(replacement);
		if (!script || (!replacement.empty() && !with))
			return Aurie::AURIE_OBJECT_NOT_FOUND;
		CScript*& slot = detail::S().watches[script].redirect;
		if (slot && with && slot != with)
			detail::Warn("[GmScriptHooks] %s was already redirected to %s; the redirect to %s replaces it",
				script->m_Name, slot->m_Name, with->m_Name);
		slot = with;
		return Aurie::AURIE_SUCCESS;
	}

	// Calls `fn` when `name` returns (every script when `name` is empty), with the value the
	// caller is about to receive; `fn` may replace it. Hooks of one script fire in the order
	// they were added, observe-all hooks first. A redirected call fires the replacement's
	// post-hooks, like its observers. The first call installs the return-path detours; it
	// fails (and nothing is hooked) if they cannot be located on this runner.
	//
	// Not seen: calls that do not go through VM_PushFrame (the code the interpreter is entered
	// with: object events, scripts started from native code), frames discarded by a GML
	// exception, and the pre-2.3 fall-off-the-end return.
	inline Aurie::AurieStatus AddPostHook(std::string_view name, PostObserver fn, void* user = nullptr)
	{
		detail::State& s = detail::S();
		if (!fn)
			return Aurie::AURIE_INVALID_PARAMETER;
		if (!s.original)
			return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
		CScript* script = name.empty() ? nullptr : Find(name);
		if (!name.empty() && !script)
			return Aurie::AURIE_OBJECT_NOT_FOUND;
		Aurie::AurieStatus st = detail::InstallReturnHooks();
		if (!AurieSuccess(st))
			return st;
		detail::PostList& list = script ? s.watches[script].post : s.postAll;
		list.items.emplace_back(fn, user);
		list.live++;
		s.postCount++;
		return Aurie::AURIE_SUCCESS;
	}

	// Removes one registration of (fn, user) on `name`; safe from inside a post-hook.
	inline Aurie::AurieStatus RemovePostHook(std::string_view name, PostObserver fn, void* user = nullptr)
	{
		detail::State& s = detail::S();
		CScript* script = name.empty() ? nullptr : Find(name);
		if (!name.empty() && !script)
			return Aurie::AURIE_OBJECT_NOT_FOUND;
		detail::PostList* list = &s.postAll;
		if (script)
		{
			auto it = s.watches.find(script);
			if (it == s.watches.end())
				return Aurie::AURIE_OBJECT_NOT_FOUND;
			list = &it->second.post;
		}
		if (!detail::RemoveFrom(*list, fn, user))
			return Aurie::AURIE_OBJECT_NOT_FOUND;
		s.postCount--;
		return Aurie::AURIE_SUCCESS;
	}

	// Runs `fn` instead of the body of `name` (a script, not ""), on every call: from bytecode
	// (call.i, method calls, script_execute) and from native code (built-ins such as script_execute).
	// Order for one call: observers -> replacements -> (body, if all declined) -> post-hooks.
	// Several replacements of one script form a chain: the newest runs first, and a
	// replacement that declines (returns false) passes the call to the next older one, the
	// last to the body. Adding a replacement to a script that has one logs a warning. A
	// redirect is applied first; the replacements of the script that actually runs apply.
	// The first call installs the return-path detours and a detour on VM::Exec.
	inline Aurie::AurieStatus Replace(std::string_view name, Replacement fn, void* user = nullptr)
	{
		detail::State& s = detail::S();
		if (!fn || name.empty())
			return Aurie::AURIE_INVALID_PARAMETER;
		if (!s.original)
			return Aurie::AURIE_MODULE_INITIALIZATION_FAILED;
		CScript* script = Find(name);
		if (!script)
			return Aurie::AURIE_OBJECT_NOT_FOUND;
		Aurie::AurieStatus st = detail::InstallReplaceHooks();
		if (!AurieSuccess(st))
			return st;
		auto& list = s.watches[script].replace;
		if (!list.empty())
			detail::Warn("[GmScriptHooks] %s already has %zu replacement(s); the new one runs first, "
				"older ones only see the calls it declines", script->m_Name, list.live);
		list.items.emplace_back(fn, user);
		list.live++;
		s.replaceCount++;
		if (script->m_Code)
			s.replacedCode[script->m_Code] = script;
		return Aurie::AURIE_SUCCESS;
	}

	// Removes one Replace registration of (fn, user) on `name`. Safe from inside a
	// replacement (also the running one); calls already in progress finish normally.
	inline Aurie::AurieStatus Unreplace(std::string_view name, Replacement fn, void* user = nullptr)
	{
		detail::State& s = detail::S();
		CScript* script = Find(name);
		auto it = script ? s.watches.find(script) : s.watches.end();
		if (it == s.watches.end() || !detail::RemoveFrom(it->second.replace, fn, user))
			return Aurie::AURIE_OBJECT_NOT_FOUND;
		s.replaceCount--;
		if (it->second.replace.empty())
			s.replacedCode.erase(script->m_Code);
		return Aurie::AURIE_SUCCESS;
	}

	// Live replacements of `name` (0 if none or unknown).
	inline size_t ReplacementCount(std::string_view name)
	{
		CScript* script = Find(name);
		auto& w = detail::S().watches;
		auto it = script ? w.find(script) : w.end();
		return it == w.end() ? 0 : it->second.replace.live;
	}

	// Bytes of VM stack in use below the current frame of `vm` (ScriptCall::vm): constant for
	// calls from the same call site, so a replacement can check that calls leave no drift.
	inline int StackInUse(void* vm)
	{
		using namespace detail;
		if (!vm)
			return 0;
		return (int)(Field<uint8_t*>(vm, VMExec_StackBase) + Field<int>(vm, VMExec_StackSize) -
			Field<uint8_t*>(vm, VMExec_Frame));
	}

	struct ReplaceStats
	{
		uint64_t bytecode;   // replaced calls from bytecode (stub path)
		uint64_t native;     // replaced calls entered from native code (VM::Exec)
		uint64_t declined;   // calls every replacement declined (the body ran)
		uint64_t orphans;    // stub frames without a record (should stay 0)
	};
	inline ReplaceStats GetReplaceStats()
	{
		auto& s = detail::S();
		return { s.replacedBytecode, s.replacedNative, s.declined, s.orphanStubs };
	}
	inline void* ExecAddress() { return detail::S().execTarget; }

	// Return-path counters, for tests and diagnostics.
	struct ReturnStats
	{
		size_t pending;      // side-stack records (calls of post-hooked scripts in progress)
		uint64_t paired;     // returns matched to their call
		uint64_t dropped;    // records of frames discarded by VM_PopFrame (exception unwinds)
		uint64_t stale;      // records discarded because their frame was gone or mismatched
	};
	inline ReturnStats GetReturnStats()
	{
		auto& s = detail::S();
		return { s.frames.size(), s.paired, s.dropped, s.stale };
	}
	inline void* RetHandlerAddress() { return detail::S().retTarget; }
	inline void* ExitHandlerAddress() { return detail::S().exitTarget; }
	inline void* PopFrameAddress() { return detail::S().popTarget; }
}
