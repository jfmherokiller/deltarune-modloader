# 14. UNDERTALE (GMS 1.4, x86) runner structures for a 32-bit port

Static pass in IDA 9.1 (Hex-Rays) on the Steam `UNDERTALE.exe`:

- SHA-256 `c8c4191026bf5587a6fad120855b8b82ffb4fa0c3eaf10515be472ad84248e58`, linked 2017-07-19,
  "hudson GMRed" GMS 1.4 runner (banner `YoYo Games Runner v1.0(999)[r32908]`), data.win bytecode 16.
- **Addresses are VAs with the default image base `0x400000`** (RVA = VA - 0x400000).
- Every batch ran on a throwaway copy of the database (`tools/ida/ida_run.sh`). Scripts:
  `tools/ida/ida_probe.py` (string/xref/decompile/disassembly probe driven by a JSON command list)
  and `tools/ida/ida_gm14_resolve.py` (finds every item below from anchors only, no addresses;
  its output is the anchor table at the end).
- Labels: **CONFIRMED** = read from Hex-Rays output or disassembly; **INFERRED** = from usage or
  naming, not traced end to end; **NOT FOUND** = absent in this exe.
- Hex-Rays shows several cdecl functions as `__usercall ...@<edi>/<ebp>` with one extra leading
  argument (a saved register). The call sites (`push` count and `add esp, N`) give the real
  argument lists used below.
- Several VM functions carry wrong FLIRT library names in the database: `0x54DFD0` is labelled
  `DebuggerProbe` and `0x54E1E0` `__ValidateEH3RN`; both are the interpreter loops (section 4).

Main conclusion: the UT runner is much closer to the 2.3 runner than expected. It has `YYObjectBase`,
`CCode`/`VMBuffer`/`CScript` with RTTI, a 32-entry opcode handler table with pre-decoded (threaded)
handlers, `VM_PushFrame`/`ret`/`exit`/`VM_PopFrame`, and 16-byte RValues with the kind at `+12`. What
differs is mostly field offsets (32-bit pointers), the built-in table entry (inline 64-byte name), the
array representation (2D, refcounted, copy-on-write), and the absence of a YYRunnerInterface.

## 1. RValue

**CONFIRMED** (FREE paths in `0x407CF0`, `0x53E760`, `0x5109E0`; type switch in `YYGetInt32` `0x53BA30`):

| Off | Field |
|---|---|
| `+0` | payload, 8 bytes (double, int32, int64, or a pointer in the low dword) |
| `+8` | flags (bit 3 on a kind-3 pointer = owned, deleted through its vtable on free) |
| `+12` | kind; always tested as `kind & 0xFFFFFF` |

Size 16, same as x64 2.3. Kinds used in the code: `0` real, `1` string, `2` array, `3` ptr,
`5` undefined, `6` object (`YYObjectBase*`), `7` int32, `0xA` int64, `0xD` bool, `0xE` iterator,
`0xFFFFFF` unset. A payload needs freeing when `((kind - 1) & 0xFFFFFC) == 0` (kinds 1–4).
Kind 12 (method) is not present.

- **String (kind 1)**: payload is a refcounted `RefString` = `{char* str +0, int refCount +4, int size +8}`.
  Release: `if (--ref == 0) { MemoryManager::Free(str); str = 0; size = 0; sub_407AA0(p); delete p; }`
  (`0x53E760` case 1). Copy = `++ref`. **CONFIRMED.**
- **Array (kind 2)**: payload is a 1.4 2D `RefDynamicArrayOfRValue` = `{int refCount +0,
  {int length; RValue* items}* rows +4, RValue* owner +8, ? +0xC, int rowCount +0x10}`; rows are
  8-byte entries. Copy = `++ref; if (!owner) owner = dst` (copy-on-write owner). Free walks every
  row's items, frees them, then the row block and the array (`0x407CF0`). `array_equals`
  (`0x506C10`) compares `rowCount` (`+0x10`) and each row's `length`. **CONFIRMED.**
- **FREE_RValue**: `0x407CF0` `void FREE_RValue__Pre(RValue*)` (cdecl, handles kinds 1–3); callers
  always inline the kind test and then set `{0, flags 0, kind 5}`. **CONFIRMED.**
- **COPY_RValue**: no stand-alone function found; it is inlined (switch on kind: 0/0xD copy double,
  1 ++ref, 2 ++ref + owner, 3/6/7/0xE copy pointer, 0xA copy 8 bytes) in `Code_Execute`, `script_execute`
  and `variable_instance_get`. `0x53D1B0` reads a variable slot (with array index) into a result RValue. **INFERRED.**
- **Set string**: `0x54FAF0` `(RValue* dst, const char* s)` frees `dst` and stores a new string
  (used to return `"ERROR"` in `0x53EA70`). **INFERRED.**

## 2. Instances

- **Class hierarchy (RTTI, CONFIRMED)**: `YYObjectBase` (vtable `0x6DC378`), `CInstanceBase`
  (`0x6DC2A8`), `CInstance` (`0x6DC9C4`), `CScript` (`0x6E17C4`), `CCode` (`0x6FB14C`), `VMBuffer`,
  `CVariableList`. The strings `YYObjectBase` and `CScript` the scanner counted are the RTTI type names
  `.?AVYYObjectBase@@` / `.?AVCScript@@`, not code anchors.
- **YYObjectBase** (ctor `0x440AB0`, thiscall `(this, slotCount, defaultKind)`, 0x48 bytes from
  the free-list allocator `0x441290`): **CONFIRMED**

  | Off | Field |
  |---|---|
  | `+0x00` | vtable |
  | `+0x04` | `RValue* slots` (variable storage, 16-byte RValues) |
  | `+0x14` / `+0x1C` | slot count / capacity |
  | `+0x20` | `CVariableList*`, only allocated when GEN8 flag `0x8000` is set (`byte_A2B462`) |
  | `+0x30` | value from `sub_4405E0` (purpose not traced) |
  | `+0x34` | object class (2 = script function object, checked in `0x579A80`) |
  | `+0x3C` | default kind passed to the ctor |

  Slot access: `0x442330` thiscall `RValue* GetSlot(this, int idx)` = `slots + 16*idx`, or a
  `CVariableList` lookup (`sub_442260`) when `slots` is null.
- **CInstance** derives from YYObjectBase: its ctor (`0x443570`, thiscall) first runs the YYObjectBase
  ctor on `this`. Fields we need: `+0x60` **id** (`instance_find` returns `*(int*)(inst+0x60)`),
  `+0x64` **object_index** and `+0x68` `CObjectGM*` (set by `SetObject` `0x440E40`), `+0x4C`/`+0x4D`
  "marked/deactivated" bytes (skipped by `instance_find`/`instance_exists`). **CONFIRMED.**
- **Instance variables**: `Variable_GetValue_Direct` (`0x40DE00`, cdecl
  `(CInstance*, int varId, int arrayIndex, RValue* out)`): `varId <= 9999` → built-in getter table;
  otherwise `GetSlot(inst, varId - 100000)` then copy. So instance variables live in the YYObjectBase
  slot array, indexed by VARI id - 100000, exactly the 2.3 VM id scheme. **CONFIRMED.**
- **Global instance**: `g_pGlobal` = `0x80894C` (`CInstance*`), used by `variable_global_get`
  (`0x50D710`) with `Variable_Global_GetValue` `0x40DCC0 (varId, arrayIndex, out)`. Name → slot:
  `0x53F2B0 (inst, name)` (global table `0x53EDA0` when the instance is the global one). **CONFIRMED.**
- **Instance lookup by id**: inline hash map, buckets `*0x7B54CC`, mask `0x7B54D0`, node
  `{?, next +4, id +8, CInstance* +0xC}` (`variable_instance_get` `0x5109E0`). Iteration over
  instances/objects uses the iterator `0x44F7A0`/`0x44F860`. **CONFIRMED** (map), name INFERRED.
- `@@GlobalScope@@`, `@@This@@` and the other `@@...@@` names are VM intrinsic built-ins registered
  by `0x58FAD0` (via `Function_Add`), called from the `YoYo..` registration group (`0x5268C0`). **CONFIRMED.**

## 3. Code objects

- **CCode** (ctor `0x53C0D0`, thiscall `(this, codeIndex, flag)`, `retn 8`; dtor `0x53C2F0`): **CONFIRMED**

  | Off | Field |
  |---|---|
  | `+0x00` | vtable `0x6FB14C` |
  | `+0x04` | next (global list) |
  | `+0x08` | kind: 1/2 = bytecode/native, 3 = constant (`Code_Execute`) |
  | `+0x0C` | byte, set to 1 |
  | `+0x10` | `Locale` or a `.yydebug` string; copied to `+0x58` |
  | `+0x40..+0x4F` | constant RValue (kind 3 code) |
  | `+0x50` | **`VMBuffer*`** |
  | `+0x54` | second `VMBuffer*` (from the `.yydebug` file; usually null) |
  | `+0x5C` | **name** (`gml_Object_..._Step_0`); printed by `VM::Exec`'s `"script = %s\n"` |
  | `+0x60` | **code index** |
  | `+0x64` | native function record (`+4` = fn), used instead of the VM when set |
  | `+0x68` | byte "do not unlink" |
  | `+0x6C` | entry offset (pc start; CODE entry `+16` for bytecode >= 15) |
  | `+0x70` / `+0x74` | locals count / argument count (CODE entry `+8` / `+10`, u16) |

- **Code list**: head `0xA26324`, count `0xA26320`. The ctor **prepends**
  (`new->next = head; head = new`) when `codeIndex >= 0`. **CONFIRMED.** The x64 anchor
  `"%d code buffers added (%d)\n"` is absent; the 1.4 anchor is the CCode RTTI vtable (2 writers:
  ctor and dtor; the global the ctor stores is the head).
- **VMBuffer** (`operator new(0x1C)`, built in the CCode ctor): `+0x00` vtable, `+0x04` length (bytes),
  `+0x08`/`+0x0C` locals/args (u16), `+0x10` **bytecode pointer** (`entry+12 + *(entry+12)` on
  bytecode >= 15, else `entry+8`), `+0x14` **pre-decoded handler array**, `+0x18` pc/4 → handler index.
  `VMBuffer::Prepare` = `0x5557C0` (thiscall), fills `+0x14`/`+0x18` from the opcode table
  (`.\Files\Code\VMBuffer.cpp`). **CONFIRMED.**
- **CScript**: `+0x00` vtable `0x6E17C4`, `+0x04` owned object (freed via `sub_4ACE70`), `+0x08`
  **`CCode*`** (`0x478D20` thiscall returns it), `+0x14` **name** (printed by `"script call = %s\n"`).
  Script array `g_ScriptArray` = `0x8099B4` (`CScript**`), count `0x8099BC`; `Script_Data(int)` =
  `0x479660` (cdecl, bounds-checked), `Script_Exists` = `0x479590`. **CONFIRMED.**

## 4. VM

- **VM::Exec** `0x553F30`: only referrer of `"script = %s\n"`. cdecl, 9 arguments:
  `(CCode*, CInstance* self, CInstance* other, RValue* result, YYObjectBase* locals, int argc,
  RValue* args, int flags, ? a9)`. Allocates a 0x4000-byte VM stack (`VM_Exec.cpp` line 7803), copies
  `argc` args to its top, sets `g_VMArgs`/`g_VMArgCount`, creates a locals object when `locals` is
  null, runs a loop, frees. 4 callers: `Code_Execute` and three JS-method call paths
  (`0x579A80`, `0x579BF0`, `0x579D80`). **CONFIRMED.** Unlike x64 there is no argument padding to
  `CCode` argc and no copy-back.
- **Loops**: `VM_Loop` `0x54DFD0` (normal play; FLIRT name `DebuggerProbe`) and `VM_LoopDebug`
  `0x54E1E0` (when the debug server `0x7E15B8` exists; FLIRT name `__ValidateEH3RN`). `VM_Loop` reads
  `handler = vm->handlers[vm->handlerIndex]`, decodes the instruction at `bytecode + pc`, advances `pc`,
  calls the handler, and after `pc >= codeLength` pops remaining frames through `VM_PopFrame` and
  pushes real 0. On exit it copies `*sp` into `result` when `sp < vm->frame`. **CONFIRMED.**
- **Opcode handler table** `g_VMOpHandlers` = `0x7B88F0`, 32 dwords, indexed by `(instr >> 24) & 0x1F`
  (a table, not a switch). Entry `0x19` = DoCall `0x5531E0`, `0x1C` = **ret** `0x54D930`, `0x1D` =
  **exit** `0x54DF70`, `0x1E == 0x1F` = `0x54B550` (same quirk as DELTARUNE). Operand-size table
  `0x7B88B0` (16 dwords) sits right before it. `VMBuffer::Prepare` substitutes fast handlers: `0x5531A0`
  for `call.i` of a script, `0x54CE10` for `call.i` of a built-in, `0x54B360`/`0x5407F0` for opcodes 5/7.
  **CONFIRMED.**
- **Handler ABI**: cdecl `RValue* Handler(uint32 instr, RValue* sp, uint32* operands, VMExec* vm)`,
  returns the new `sp` (`VM_Loop` call `v14(v6, v2, v7, a1)`). **CONFIRMED.**
- **DoCall** `0x5531E0` (only referrer of `"DoCall :: Execution Engine type error"`). For `call.i`
  (`(instr >> 16) & 0xF == 2`), id = `*operands`, argc = `instr & 0xFFFF`:
  - `id < 100000`: built-in `the_functions[id]` (stride 80): `g_pFunction (*0xA2B46C) = entry;
    entry->fn(&tmp, vm->self, vm->other, argc, sp)`; then frees the args and writes `tmp` at the slot
    of the last argument;
  - `100000 <= id <= 500000`: `VM_PushFrame(Script_Data(id - 100000), argc, sp, vm, 0, 0)`;
    `id == 499999` is `script_execute` (first argument is the script id);
  - `id > 500000`: extension function (`0x4B2B60`). **CONFIRMED.**
- **VM_PushFrame** `0x552E50`: only referrer of `"script call = %s\n"`. cdecl
  `Frame* VM_PushFrame(CScript*, int argc, RValue* args, VMExec*, YYObjectBase* locals, int a6)`
  (fast handler `0x5531A0` pushes 6 args, `add esp, 1Ch` includes one earlier push). Grows the stack
  (`0x5401F0`), builds the frame at `args - 0x44`, switches `vm` to the callee's `CCode`/`VMBuffer`,
  calls `VMBuffer::Prepare`, sets `g_VMArgs = args`, `g_VMArgCount = argc`, creates locals with
  `CCode+0x70` slots, increments `vm->depth`, returns the frame. **CONFIRMED.**
- **ret** `0x54D930`: if `depth > 0` it pops inline (same restore as `VM_PopFrame`), frees the callee's
  arguments, and moves the return value to `frame + 0x34 + 16*argc` (the last argument slot);
  if the frame has no saved `VMBuffer` it returns `frame + 0x44` unchanged (top-level code). **exit**
  `0x54DF70`: `depth <= 0` → `pc = codeLength`; else `VM_PopFrame(sp, vm) - 16` set to real 0 (kind 0,
  value 0; DELTARUNE pushes undefined). **VM_PopFrame** `0x54DCB0` cdecl `(RValue* sp, VMExec* vm)`. **CONFIRMED.**
- **Globals**: `g_CurrentVMExec` `0xA2B458`, `g_VMArgs` `0xA2631C`, `g_VMArgCount` `0xA2B478`,
  `-trace` flag `0xA2B475`, profiler flag `0x7E55F8`. **CONFIRMED.**
- **VMExec** (built on `VM::Exec`'s stack; offsets from `VM::Exec`, `VM_PushFrame`, `ret`, `VM_Loop`): **CONFIRMED** unless noted

  | Off | Field | | Off | Field |
  |---|---|---|---|---|
  | `+0x00` | child VMExec (set by the next `VM::Exec`) | | `+0x2C` | (saved in frame `+0x04`) |
  | `+0x04` | prev VMExec | | `+0x30` | name (`CCode+0x5C`) |
  | `+0x08` | stack base (realloc'd +0x4000 when low) | | `+0x34` / `+0x38` | `CCode+0x54` / `+0x58` |
  | `+0x0C` | locals borrowed | | `+0x3C` | stack size |
  | `+0x10` | locals (`YYObjectBase*`) | | `+0x40` | pc (byte offset) |
  | `+0x14` / `+0x18` | self / other | | `+0x44` | handler index |
  | `+0x1C` | not written (INFERRED: no `CCode*` field) | | `+0x48` | depth |
  | `+0x20` | bytecode | | `+0x4C` | code length |
  | `+0x24` | current frame | | `+0x50` | pc of the running instruction |
  | `+0x28` | `VMBuffer*` | | `+0x54` / `+0x58` | handlers / pc→index |

  The running `CCode*` is not stored; map name or `VMBuffer*` back through the code list.
- **Frame record** (0x44 bytes, `frame + 0x44 == args`, no magic): `+0x00` caller pc, `+0x04` caller
  `vm+0x2C`, `+0x08` caller argc, `+0x0C` caller frame as offset from the stack top (-1 none),
  `+0x10`/`+0x14` caller self/other, `+0x18` PushFrame's 6th arg, `+0x1C` caller `VMBuffer*`
  (0 in `VM::Exec`'s own zeroed record), `+0x20`/`+0x24` caller `vm+0x34`/`+0x38`, `+0x28` caller name,
  `+0x30` try record (0), `+0x34` caller locals-borrowed, `+0x38` caller locals, `+0x40` caller args
  offset from the stack base. **CONFIRMED.**
- **Arguments**: callee arguments are the RValues at `sp` (first argument at the lowest address),
  exposed through `g_VMArgs`/`g_VMArgCount`; not padded to the callee's declared count.

## 5. Code_Execute (YYTK `ExecuteIt`)

`0x53E760`, cdecl `bool Code_Execute(CInstance* self, CInstance* other, CCode* code, RValue* result,
int flags)` (wrapper call site `0x53EA3A` pushes 5 args, `add esp, 14h`). **CONFIRMED.**

- returns 1 at once when `-oldexec` cleared `0x7B88A8`;
- `code->kind` 1/2: native record at `+0x64` → `rec->fn(self, other)`; else if `VMBuffer` length > 0 →
  `VM::Exec(code, self, other, result, 0, 0, 0, flags, 0)` (argc/args are 0/null, not `g_VMArgs`);
- kind 3: copies the constant RValue at `code+0x40` into `result`.

The 4th argument is the result slot, as on x64. Wrappers: `0x53EA20` (reports an error on failure;
called four times from `0x4C4060` (INFERRED: event dispatch), `0x479C60`, `0x41C670`) and `0x53EA70` (stores `"ERROR"`).

## 6. Built-ins

- **Table** `the_functions`: pointer `0xA2630C`, count `0xA26310`, capacity `0xA26314`. Entry is
  **80 bytes**: `char name[64]` (inline, `strcpy`), `+0x40` fn, `+0x44` argc (-1 = variadic), `+0x48`
  byte (4th `Function_Add` arg), `+0x4C` = -1. The array is reallocated in steps of 500 entries, so
  never cache entry addresses. **CONFIRMED.**
- **Function_Add** `0x53B560` cdecl `int (const char* name, fn, int argc, char flag)`, only referrer of
  `.\Files\Code\Code_Function.cpp`; 2624 call sites. No duplicate check and no `"Function_Add being
  called twice"` string. `Function_Replace` (set fn by name) `0x53B640`. **CONFIRMED.**
- **Code_Function_Find** `0x53B710` `bool (const char* name, int* id)`: scripts (`100000+`), extensions
  (`500000+`), `script_execute` = 499999, then a linear `strcmp` over `the_functions`. No hash map, so a
  late `Function_Add` is still found by name lookups. **CONFIRMED.**
- **Register_AllBuiltinFunctions** `0x593390`, only referrer of `"Fini\n"`. Called once from the data.win
  chunk pre-scan `0x477070` when it reaches GEN8 (`"InitGMLFunctions\n"`), which runs from the game
  init `0x593580` right after `RunnerLoadGame`. Same timing as x64. **CONFIRMED.**
- **Calling convention**: cdecl `void fn(RValue* result, CInstance* self, CInstance* other, int argc,
  RValue* args)` (DoCall). Argument helpers: `YYGetInt32` `0x53BA30 (RValue* args, int i)`,
  `YYGetString` `0x53C540`. **CONFIRMED.**
- **Built-in variables**: `Variable_BuiltIn_Add` `0x40EFC0` cdecl `(name, getter, setter)` (only referrer
  of `"INTERNAL ERROR: Adding too many variables"`, `cmp eax, 1F4h`). Table `0x7DF340`, 16-byte entries
  `{char* name, getter, setter, bool canSet}`, count `0x7E1284`, max 500. Getter:
  `getter(CInstance*, int arrayIndex, RValue* out)`; built-in ids are `< 10000`. **CONFIRMED.**

## 7. File IO and game loading

- **ReadEntireFile** `0x44A4E0` cdecl `void* (const char* utf8Path, int* outSize)`: `_wfopen(..,"rb")`,
  `setvbuf 0x8000`, size via `fgetpos`, allocates with **`MemoryManager::Alloc` `0x693100`**
  `(size, file, line, clear)` (cdecl; `Free` `0x693260`, `Realloc` `0x693440`). One of two
  `LoadSave.cpp` referrers (the other, `0x44B3F0`, is the HTTP reader). **CONFIRMED.**
- **Wrappers**: bundle read `0x44C380` (`bundle path → ReadEntireFile`), save read `0x44C320`, bundle
  exists `0x44C3E0` → `FileExists` `0x44A6C0`. **CONFIRMED.**
- **Path mappers**: bundle converter `0x44A7F0` and **save-path mapper** `0x44AAB0`, both cdecl
  `(char* out, int outSize, const char* in)`. `0x44AAB0` is the only referrer of
  `"Error! not allowing save with filename '%s'\n"` (note the `\n`; the x64 resolver's string differs).
  Paths under cwd/the game dir are redirected to the save dir (`"Warning! Save location - redirected
  to: '%s'"`). **CONFIRMED.**
- **FOpen** `0x447800` cdecl `(const char* path, const char* mode)`: for read modes it tries the bundle
  read wrapper, then the save read wrapper. One of four `LoadSaveFOpen.cpp` referrers (the others:
  HTTP context ctor `0x447390`, text CRLF helper `0x447CC0`, HTTP header parser `0x447ED0`). **CONFIRMED.**
- **data.win location**: `WinMain` `0x5DBE90` builds `<exe dir>\data.win` from a UTF-16 literal at
  `0x776180` (the only `data.win` in the exe; IDA shows it as code pointers), sets the game path
  `ArgList` (`0xA18EE4`) if `_wfopen` succeeds, then parses the command line (`0x5924A0`): `-game <path>`
  replaces `ArgList`. **RunnerLoadGame** `0x4781B0` (only referrer of `"RunnerLoadGame: %s\n"`) loads
  `options.ini` next to it, `.yydebug`, then the game file with the bundle read wrapper (save-dir
  wrapper when the path is outside the bundle), into `0x80896C`/size `0x808970`. Without a path it opens
  a file dialog (`0x478A50`). **CONFIRMED.**

## 8. Graphics (D3D9)

| What | Address | Status |
|---|---|---|
| Device creation (`Direct3DCreate9`/`Ex`, `IDirect3D9::CreateDevice` = vtbl `+0x40`) | `0x4CC380` | CONFIRMED |
| `IDirect3DDevice9*` global | `0xA24058` | CONFIRMED |
| Present wrapper (`device->Present(0,0,0,0)` = vtbl `+0x44`) | `0x4CBBD0` | CONFIRMED |
| `Reset` handling | `0x4CB460` | CONFIRMED (strings `Reset() Failed: %X`) |
| `GR_D3D_Init` caller | `0x478650` | CONFIRMED |

## 9. 1.4 vs 2.3 differences that affect a shared abstraction

- **Pointers are 4 bytes**, so every struct offset differs (CCode, VMExec, frame, CScript), while
  RValue stays 16 bytes with kind at `+12`.
- **Arrays** are 2D `{ref, rows{len, items}, owner, ?, rowCount}` with copy-on-write; 2.3 has 1D
  arrays of RValues (nested arrays for 2D) and a different `RefDynamicArrayOfRValue`.
- **No structs/methods**: kind 6 objects exist only for the JS-style runtime (`@@New...@@`,
  GEN8 flag `0x8000`); no kind 12 (method). `DoCall` never binds a method self.
- **Built-in table entry** has an inline `char[64]` name and 80-byte stride; 2.3 entries hold a
  `const char*`. Lookup is linear; no duplicate check.
- **No YYRunnerInterface**: no `YYExtensionInitialise`, no `@@CopyStatic@@`, no `is_nan`. Everything
  YYTK derives from the interface must come from string anchors instead.
- **Code_Execute passes no arguments** to `VM::Exec` (argc 0), and `VM::Exec` does not pad or copy
  back arguments. The `exit` op returns real 0, not undefined. No `0xAABBCCDD` frame magic.
- **CCode has no `CScript`/prototype pointers**; `VMExec` holds no `CCode*`. Use name (`+0x30`) or
  `VMBuffer*` (`+0x28`) and the code list.
- **String ownership** is the same refcounted model (`RefString`), but allocation goes through
  `MemoryManager::Alloc(size, file, line, clear)` instead of the 2.3 `MemoryManager::Alloc` variants.

## Our layer → UT equivalent → resolver anchor

Counts are matches in `UNDERTALE.exe` (strings: number of strings / referring functions).

| Our layer (x64) | UT equivalent | Resolver anchor (x86) | Count | Status |
|---|---|---|---|---|
| `VM_PushFrame` (`vm_hooks.hpp`) | `0x552E50` | `"script call = %s\n"` | 1/1 | CONFIRMED |
| `VM::Exec` | `0x553F30` | `"script = %s\n"` | 1/1 | CONFIRMED |
| `DoCall` | `0x5531E0` | `"DoCall :: Execution Engine type error"` | 1/1 | CONFIRMED |
| `g_VMOpHandlers` | `0x7B88F0` | 32 `.text` dwords with `[0x19] == DoCall` | 1 table | CONFIRMED |
| `ret` / `exit` handlers | `0x54D930` / `0x54DF70` | table entries `0x1C` / `0x1D` | — | CONFIRMED |
| `VM_PopFrame` | `0x54DCB0` | first `call` in the `exit` handler | — | CONFIRMED |
| `Code_Execute` (ExecuteIt) | `0x53E760` | `E8 ?? ?? ?? ?? 8A D8 83 C4 14`, target that calls `VM::Exec` | 3 hits, 2 → `0x53E760` | CONFIRMED |
| `ResolveCodeListHead` | head `0xA26324`, count `0xA26320` | RTTI `??_7CCode@@6B@` writers → global stored in ctor (`"%d code buffers added"` absent) | 2 writers | CONFIRMED |
| Script lookup (`CScript`) | `Script_Data` `0x479660`, array `0x8099B4` | `05 60 79 FE FF 50 E8` (`add eax,-100000; push; call`) | 3 hits, 1 target | CONFIRMED |
| `Function_Add` | `0x53B560` | string ending `\Code\Code_Function.cpp` | 1/1 | CONFIRMED |
| `the_functions` | ptr `0xA2630C` (count `+4`) | `push offset` (realloc target) in `Function_Add` | — | CONFIRMED |
| `Register_AllBuiltinFunctions` | `0x593390` | `"Fini\n"` | 1/1 | CONFIRMED |
| Built-in variable table | `0x7DF340`, count `0x7E1284` | `"INTERNAL ERROR: Adding too many variables"` | 1/1 | CONFIRMED |
| `ReadEntireFile` | `0x44A4E0` | `\Files\IO\Win32\LoadSave.cpp` referrer with `push 0FDE9h` + `push 8000h` | 2 referrers, 1 marked | CONFIRMED |
| GmAlloc | `0x693100` | first call after the `LoadSave.cpp` push in `ReadEntireFile` | — | CONFIRMED |
| Sandbox / save-path mapper | `0x44AAB0` | `"Error! not allowing save with filename '%s'\n"` | 1/1 | CONFIRMED |
| `RunnerLoadGame` | `0x4781B0` | `"RunnerLoadGame: %s\n"` (`"not in bundle"` absent) | 1/1 | CONFIRMED |
| Default game path | `WinMain` `0x5DBE90` | UTF-16 `data.win` literal | 1 | CONFIRMED |
| `-game` handling | `0x5924A0` | `"-game"` | 1/1 | CONFIRMED |
| FOpen | `0x447800` | `LoadSaveFOpen.cpp` referrer that calls both read wrappers; not scripted | 4 referrers | CONFIRMED (address), anchor INFERRED |
| Global instance | `0x80894C` | global read in `variable_global_get` (`0x50D710`, fn pushed before its name in `Function_Add` calls); not scripted | — | CONFIRMED (address), anchor INFERRED |
| D3D device / Present | `0xA24058` / `0x4CBBD0` | `"Creating D3D device - ARGB=32bit, D24S8"` → pushed device ptr; small user calling vtbl `+44h` | 1/1, 1 | CONFIRMED |

## YYToolkit Zeus-x86 checks on UNDERTALE.exe

| Zeus function | Anchor / pattern | Count in UT | Result on UT |
|---|---|---|---|
| `FindRunnerInterfaceHookpoint` | `85 C0 0F 88 ?? ?? ?? ?? 50 E8 ?? ?? ?? ?? C7` | 0 | **fails**; UT has no YYRunnerInterface (`YYExtensionInitialise` 0). YYTK stops here, so nothing below runs unmodified |
| `FindCodeExecutionHookpoint` | `E8 ?? ?? ?? ?? 8A D8 83 C4 14` | 3 | first hit `0x53EA3A` → `0x53E760` = Code_Execute (correct); `0x53EA8E` same target; `0x644968` → `0x644680` unrelated |
| `FindScriptData` | needs `@@CopyStatic@@` built-in | 0 | **fails**; use `Script_Data` `0x479660` |
| `YYC::GetBuiltinInformation` | `3D F4 01 00 00 75 ??` | 1 (`0x40EFC5`) | would work: jnz → `lea esi, [0x7DF340 + eax]` (table), `mov esi, [0x7E1284]` (count) |
| `VM::GetBuiltinInformation` (UT is VM) | `F4 01 00 00 75 ??` | 1 (`0x40EFC6`) | **fails**: needs `movsxd`, which x86 code does not have |
| `YYC::FindRoomData` | `room_instance_clear` → `call/add/test` | 1 string | would work: `0x51AD80` → `Room_Data` `0x475B00` |
| `VM::FindRoomData` (UT is VM) | `mov/mov/test/jz` (inlined) | — | **fails**: the built-in calls `Room_Data` and tail-jumps |
| `YYC::FindFunctionsArray` / `VM::FindFunctionsArray` | `Code_Function_Find` from the runner interface | — | **unavailable**; `Code_Function_Find` is `0x53B710`, table pointer `0xA2630C` |
| `DetermineFunctionEntrySize` | `RFunctionStringRef`/`Full` sizes | — | **wrong layout**: UT entries are 80 bytes with an inline name |
| `YYC::FindArrayOffsetFromRValue` | two equal-displacement `mov`s in `array_equals` | 1 string | would return 4 (`0x506C7D`/`0x506C80`: `mov ebx,[ecx+4]; mov ecx,[esi+4]`), the rows pointer of the 1.4 array |
| `VM::FindArrayOffsetFromRValue` | `mov/call/test` | — | not evaluated; its found/not-found test is inverted in the source |
| `FindErrorSuppressionVariable` | needs `is_nan` | 0 | **fails** |
| `FindCurrentRoomData`, `FindSlotAdditionFunction`, `FindSlotAllocationFunction` | runner-interface `SetVariable`/`StructAddRValue` | — | **unavailable** (no interface; no structs) |

## Reproduce

```
tools/ida/ida_run.sh <UNDERTALE.exe.i64> tools/ida/ida_gm14_resolve.py out.txt      # every item above
tools/ida/ida_run.sh <UNDERTALE.exe.i64> tools/ida/ida_probe.py cmds.json out.txt  # ad-hoc evidence
```

`cmds.json` example: `[{"op":"str","text":"script call = %s\n","exact":true},{"op":"dec","ea":"552E50"},
{"op":"dwords","ea":"7B88F0","n":32}]`.

## Open ends

- Event dispatch above `Code_Execute` (`0x4C4060`) and the instance create/destroy paths are not traced.
- `CInstance` fields besides id/object_index (x, y, sprite...) are not mapped; the ctor (`0x443570`)
  has the full initialiser list.
- The JS-style object runtime (GEN8 flag `0x8000`, `CVariableList`) is off in UT (inferred from the flag
  source; confirm at run time before relying on `YYObjectBase+0x20` being null).
- No run-time verification was done (no game launched).
