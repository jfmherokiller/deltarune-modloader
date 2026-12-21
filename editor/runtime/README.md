# RunnerEditor runtime bridge (read-only, plus opt-in scalar writes)

This is a generic x64 Aurie/YYToolkit **v5** plugin for Runner Studio. It is not
specific to DELTARUNE. Building it does **not** install, inject, launch, close, or
change any game. No code execution, arbitrary commands, global writes, asset
replacement, or screenshot endpoint exists unless the owner explicitly enables the
separate, local-only automation channel described below.

## Build and verify

From the repository root on Windows with the Visual Studio x64 C++ tools:

```bat
editor\runtime\build.bat
editor\runtime\build.bat test
node --test editor/runtime/tests/native-interop.cjs
node --test editor/tests/runtime.test.cjs
```

Output: `editor/runtime/build/RunnerEditor.dll`. Build scripts only write under
`editor/runtime/build`; headers are copied from the current `external/YYToolkit`
fork, with its HEAD recorded in `build/YYTK_SOURCE_COMMIT.txt`. Runtime uses the
MSVC dynamic CRT, matching the existing YYTK plugin build conventions.

The Node tests create explicitly labelled SYNTHETIC local named-pipe fixtures.
When `build/native-tests.exe` exists, they also launch that isolated test executable
and read the **production C++ transport** via Node. This is not live-game proof.
Native tests compile/run four executables: telemetry, inspector protocol/value
formatting, inspector transport, and the inspector sampler against an explicitly
synthetic minimal YYTK interface. They cover strict parsing, UTF-8/JSON and response
bounds, exact int64 display, opaque containers, pagination, enumeration status,
builtin routing, dead/duplicate instance IDs, budgets and injected SEH faults.
Transport tests use real Win32 pipes, inspect the actual current-user-only DACL,
exercise malformed/oversized/fragmented frames, queued expiry, one outstanding
request, disconnect/recovery, and bounded idle/nonreading/parked-callback shutdown.
The Node interoperability test issues 40 immediate sequential requests through the
production client and C++ pipe. This proves transport compatibility, not game reads.
Each new behavior group was observed failing before its implementation (RED).

## Integration contract

```js
const runtime = require('./lib/runtime.cjs');
await runtime.discover(); // Windows: [{ pid, pipe }]; Wine relay: [{ pid, scope, endpoint }]
await runtime.snapshot(entry); // a discovered entry (or a PID); validated JSON; rejects invalid/stale/offline peers
```

* Pipe: `\\.\pipe\RunnerEditor-<decimal PID>`; local Windows pipes only, no TCP.
* `discover()` enumerates exact pipe names without connecting or sending data.
  It returns up to 256 unique entries sorted by PID. A name is a candidate, not
  proof that a game or compatible plugin is running; call `snapshot()` to verify.
* A connection receives one UTF-8 newline-terminated JSON object immediately,
  with no request or command sent by the client. Reconnect for each snapshot.
* The client deadline covers connect and the complete frame: **1200ms**. Frame
  maximum: **4096 bytes**. Invalid UTF-8/JSON/schema, truncated frames, PID mismatch,
  unsafe capability flags, and sample ages above **3000ms** are rejected.
* `sampledAt`, when supplied, is Unix epoch milliseconds and also checked for
  staleness/future skew. `ageMs` is required and is calculated using
  `GetTickCount64` on the server; it is not derived from the wall clock.
* No implicit game-specific values: **chapter and gold are absent**. Future
  adapters may add optional game fields without changing the generic transport.

```json
{
  "protocol": 1,
  "pid": 1234,
  "room": "room_name_or_null",
  "events": 123,
  "sampledAt": 1790000000000,
  "ageMs": 20,
  "runnerType": "unknown",
  "capabilities": { "inspect": true, "liveCode": false, "liveAssets": false }
}
```

The JSON above is a schema illustration, **not observed game data**. `room` is a
string of at most 512 UTF-8 bytes or JSON null. `events` counts observed object-call
callbacks outside telemetry reentrancy and is captured at sample time.
Before the first successful sample, the bridge reports an invalid/old timestamp
and age, which the client intentionally rejects. Paused or stalled games age out.

## Sampling and runner compatibility

`EVENT_OBJECT_CALL` drives sampling without matching any game object/event name.
The first callback thread is recorded; other threads are ignored. A thread-local
reentrancy guard excludes nested telemetry calls. Monotonic throttling limits
telemetry reads to once per 250ms. Telemetry uses `GetBuiltin("room")` and
`CallBuiltinEx("room_get_name")`, as in the existing generic YYTK probe. Inspector
requests are sampled separately on this same established thread, at most one at a
time; neither pipe worker constructs or destroys RValues.
All `RValue` work is inside the game-thread callback. The telemetry worker receives
only a copied fixed-size POD snapshot; the inspector worker receives owned strings
and scalar fields, never engine pointers. Publishing/request pickup uses try-locks
and never waits for the pipe worker. Aurie interface lookup/version check/callback registration are
framework setup calls, performed in Aurie's initialization context.

The inspected public v5 interface does not expose a supported runner-type query.
Therefore `runnerType` is **unknown**, not inferred from an old log, process name,
or undocumented struct. VM and YYC availability depends on compatible YYTK hooks.
In particular, YYC does **not** imply support for loose GML or bytecode replacement.
`liveAssets` is always false. `liveCode` is true only while the live channel below runs and
the shared GmlRuntime reports its in-game compiler ready and this runner able to link code
(`gmlrt::Ready`: a YYToolkit with `ExecuteCodeObject`, the current compiler in
`<game>/mods/tools/compiler`, a GmlRuntime owner with interface 1.1+).

## Live code channel (ROADMAP 16)

`\\.\pipe\RunnerLive-<pid>` (relay channel `live`) carries Runner Studio's **Apply live** /
**Revert live**. It starts with the Tier B write service (`RUNNER_EDITOR_WRITES=0` disables
both) and only when the process-wide GmlRuntime could be attached. Same DACL, remote-client
rejection and first-instance rules as the other pipes. One newline-terminated request per
connection (`source/LiveCode.{hpp,cpp}`; fields are `=` plus percent-encoding):

```text
session
apply     <nonce> <request id> =<target> =<GML body>     body at most 64 KiB (line 192.5 KiB)
revert    <nonce> <request id> <replacement id>
release   <nonce> <request id>                           revert everything this session applied
heartbeat <nonce> <request id>                           renew the five-second lease
status    <nonce> <request id>                           the recorded result of an earlier request
decompile <nonce> <request id> =<script or gml_* name>   read-only: the GML the VM runs now (ROADMAP 68)
```

`decompile` (VM only; YYC answers `code:"unsupported"`) calls `gmlrt::DecompileLive` on the game
thread and adds `generated:true`, `source` (at most 256 KiB of GML, else `code:"tooLarge"`),
`entry` (the code entry decompiled: a script's `gml_GlobalScript_*` file, or a live body), `bytes`
and `digest` (length and xxh64 of the copied bytecode), `id` (the live replacement it shows, 0 =
game code), `owned` (applied by this session) and `body`. It is never remembered for `status` and
repeating it is harmless; replies can reach `LiveMaxResponse` (516 KiB). Mappings and refusals:
`../ARCHITECTURE.md`, "Live VM decompilation".

There is no eval: the target must be an existing script (`gml_Script_<name>`) or `gml_*` code
entry, compiled in the game (`gmlrt::ApplyLive`) and replaced in place (ROADMAP 42). The nonce
is per process and separate from the Tier B one. Replies (protocol 4) carry `outcome`
(`applied`/`rejected`/`unknown`), the replacement `id`, a `code` and an `error` (compiler output
cut to 3000 bytes on a UTF-8 boundary). Request IDs are remembered (64), so a repeated ID
returns the first result and never applies twice. A revert only accepts IDs this session
applied (other plugins share the GmlRuntime). An apply waits up to `LiveJobMilliseconds` (6 s)
for the game thread, which compiles synchronously; past that the reply is `unknown` and the
editor asks `status`. A session without a heartbeat for five seconds of game-thread time is
reverted by the game; module unload reverts too. Call counting and the CLR start are deferred
to the first game-thread callback (see the comment on `DeferredInit` in `ModuleMain.cpp`).

## Security and lifecycle limits

* The pipe DACL grants read/write only to the process user. Windows
  `PIPE_REJECT_REMOTE_CLIENTS` is mandatory. `FILE_FLAG_FIRST_PIPE_INSTANCE` avoids
  silently joining an existing server name. Node needs duplex pipe access, but the
  telemetry v1 worker never reads clients. The independent inspector v2 pipe reads
  only the three strictly validated read-only requests documented below.
* The worker uses overlapped connect/write; writes have a 250ms deadline, followed
  by a bounded consumption grace period. No unbounded `FlushFileBuffers` occurs.
* Stop signals a manual-reset event. The worker owns cancellation and waits for
  cancelled I/O completion before reusing its `OVERLAPPED`/buffer. Unload joins for
  at most 1500ms; if cancellation does not complete, resources are retained rather
  than freed under the thread. There is no forced thread termination.
* **The plugin is pinned until process exit. Hot reload / physical DLL unloading
  is not supported; restart the game through its normal UI to update it.**
  ModuleUnload stops future sampling and the pipe worker. Pinned code/POD cache
  remain resident so parked/in-flight callbacks cannot execute freed instructions.
* The current YYTK fork automatically erases a plugin's callbacks before its
  ModuleUnload, but its callback vector has no dispatch/removal synchronization.
  Consequently **arbitrary live Aurie/YYTK unload cannot be certified safe** without
  a framework change outside this component's ownership. Runner Studio should
  disconnect its client only, not request runtime framework/plugin unload.
* This is same-user local telemetry, **not peer authentication**. Another process
  running as the same user can impersonate an endpoint; never treat a snapshot as
  authority to perform writes or execute code. Discovery is not game identification.
* Live sampling has been verified in DELTARUNE's chapter-select launcher after a
  Steam launch: fresh `PLACE_CHAPTER_SELECT_2x` snapshots and an advancing event
  counter from the confirmed DELTARUNE process. The connector was installed alone;
  existing loader/framework binaries were not replaced. Chapter-transition
  reconnection was verified live on 2026-12-17 (ROADMAP 14,
  `docs/testing/ingame-test-session.md`). Dwarf Eats Mountain and live Aurie unload
  remain unverified.
* Linux registry entries: under Wine/Proton the relay publishes
  `RunnerEditor-<wine pid>-<scope>.json` = `{protocol, pid, scope, port, token, unixPid?, unixStart?}`
  in `RUNNER_STUDIO_RUNTIME_DIR`, else `$XDG_CACHE_HOME/runner-studio`, else
  `~/.cache/runner-studio`. Wine PIDs are unique only inside one prefix (Dwarf is always 32),
  so `scope` is the first 128 bits (hex) of SHA-256 over the prefix path (`WINEPREFIX`, else
  `$HOME/.wine`); the path itself is never written. `discover()` then returns
  `{ pid, scope, endpoint }`, and every client call takes that entry; a bare PID still
  works while only one entry uses it and is refused as ambiguous otherwise. Entries from
  older relays (`RunnerEditor-<pid>.json`, no `scope`) are still listed with `scope: null`.
  An entry whose body disagrees with its name is invalid: never listed, never deleted.
  `TcpRelay::Stop` and discovery's stale-entry pruning delete a file only while it still
  holds the token that was published or judged stale.
* Liveness: `unixPid`/`unixStart` written by `UnixIdentity()` are wineserver's, not the
  game's (Wine serves `/proc/self/stat` from wineserver), and wineserver keeps an exited
  process's listening socket open. So an entry is listed only if the relay answers an
  authenticated `RUNNER-RELAY/1 <token> ping` with `RUNNER-RELAY/1 pong`.
* Live check (DELTARUNE under proton-cachyos-slr, 2026-12-19): launcher (Wine PID 424) and a
  SYNTHETIC relay in a second prefix (Wine PID 32) were listed under different scopes. After
  the switch to Chapter 2 (PID 844) the exited launcher's port still accepted connections
  (wineserver) but never answered the ping. It was hidden and its file kept, and both files
  were pruned once the prefix's wineserver exited. Chapter 2 answered snapshot and inspector
  reads. Runner Studio listed only `Inspect process 32` and `Inspect process 844`, and the
  write-state labels were correct for read-only, enabled and disabled. `build.sh test` does
  not rebuild `RunnerEditor.dll`: run `build.sh` before installing.

## Read-only inspector v2

The independent `\\.\pipe\RunnerInspector-<pid>` service uses the same current-user
DACL, remote-client rejection and first-instance protection as telemetry. It is
optional: if startup fails, telemetry remains available and does **not** advertise
`capabilities.inspectVariables`. Only a successfully started inspector adds
`inspectVariables:true`; the original telemetry fixture remains unchanged.
`liveAssets` remains false; writes and live code are separate channels (below).

One connection accepts one ASCII request (LF, not CRLF), up to **128 bytes**:

```text
globals <offset>\n
instances <offset>\n
instance <id> <offset>\n
```

Offsets are decimal integers 0..1000000; IDs are 0..2147483647. No signs, whitespace
variations, extra arguments, mutation/evaluation operations or multiple commands
are accepted. Invalid frames close without a response or engine dispatch. Reconnect
for another page. The next offset is the returned offset plus `items.length`.
Pages are fresh independent samples, not stable database cursors: room/instance
changes can reorder results between pages, so refresh rather than infer continuity.

Each reply is one UTF-8 NDJSON object of at most **65536 bytes**:

```js
{
  protocol: 2, pid, kind: 'globals' | 'instances' | 'instance',
  target: null | id, offset, items: [], hasMore: false,
  sampledAt: epochMilliseconds, ageMs: monotonicMilliseconds,
  room: null | 'room name', error: null | 'explanation'
}
```

`globals`/`instance` items: `{name,type,value,source:'dynamic'|'builtin',readOnly}`; `readOnly`
is `true` unless the scalar write pipe runs and the row is a Tier B scalar (then a read-only
row also carries `reason`; see "Scalar write pipe").
`instances` items: `{id,object}`. At most 64 items; names, values, object/room/error
strings are at most 512 UTF-8 bytes and type labels at most 64. Values are display
strings, with exact decimal int64 (never JavaScript floating-point coercion).
Arrays/structs and unknown pointer-bearing kinds are opaque summaries. There is no
array expansion/editing, raw pointer output or variable-write path. JSON escaping
can shorten a page further to fit the wire bound; `hasMore` then remains true.
Duplicate names/IDs fail closed. Error pages contain no items and `hasMore:false`;
budget exhaustion before any progress is an explicit error, not an empty-more loop.

### Sampling evidence and limits

* Globals use `GetGlobalInstance` and `EnumInstanceMembers` and read the callback's
  RValue fields directly. A callback returns true to stop. On the pinned fork
  (YYToolkit ROADMAP 22) `AURIE_SUCCESS` is returned for a full traversal, an empty
  instance (no callbacks) and an early stop, so an empty instance is an empty page;
  any other status is reported as an error. A pre-fix YYToolkit returns
  `OBJECT_NOT_FOUND` after a full traversal, which is the same status as a failed
  member lookup, so the sampler rejects it instead of guessing. When the status is not
  `AURIE_SUCCESS` and `YYTKHasFeature(ENUM_MEMBERS_SUCCESS_STATUS)` is false (any build
  older than YYToolkit 5.1), the error says "YYToolkit too old" instead.
* Instances use `instance_number(-3)` and `instance_find(-3,index)` (`all`), then
  re-resolve each ID through `GetInstanceObject`, verify its builtin `id`, and obtain
  its object name through `GetBuiltin("object_index")` plus `object_get_name`.
  Builtin signatures are present in the RE manifest. These reads were live-verified
  in DELTARUNE launcher and Chapter 3 on 2026-10-09 (details below).
* Selected instances are re-resolved for every request. Their property order is
  `id`, `object_index`, `x`, `y`, `depth`, `visible`, `persistent`, `sprite_index`,
  `image_index`, `image_speed`, `image_xscale`, `image_yscale`, `image_angle`,
  `image_alpha`, `image_blend`, `speed`, `direction`, `hspeed`, `vspeed`, followed by
  exposed dynamic members (excluding those builtin names). All builtin reads use
  `GetBuiltin`, never the dynamic-member fallback. Unavailable builtin reads return
  an error; compatibility is not inferred from the synthetic tests.
* General `ToString`/`GetKindName` is avoided. Only tagged strings use the bounded
  `ToCString` path; numeric/boolean fields are copied and formatted without runner
  conversion functions. No object/array pointer traversal is performed.
* The adapter converts at most 64 values and checks a QPC-based **4ms discretionary
  budget** between calls and enumeration callbacks. **This is not a hard frame-time
  guarantee:** the supported YYTK `EnumInstanceMembers` implementation gathers all
  names before callbacks and resolves skipped members internally. Its pre-work,
  memory allocation, individual engine calls and offset scans cannot be preempted
  or hard-capped at 64 by this plugin. Large/slow pages fail explicitly if the
  requested offset cannot be reached within the callback budget. Fixing the API's
  internal bound requires a separate YYTK change, outside this component.
* An inspector SEH/C++ fault clears its page and disables future inspector engine
  reads while keeping the pipe's fresh error replies and telemetry running.
  SEH cannot reverse damage or locks inside a faulty engine function; this is a
  fail-closed guard, not a guarantee that an incompatible runner is safe.
* Live DELTARUNE acceptance on 2026-10-09: upgraded only `RunnerEditor.dll` after
  confirming no game process, backed up its predecessor and verified installed
  bytes. Steam launcher returned 110 globals and 8 instances. After a chapter
  transition, Chapter 3 `room_dw_green_room` returned 1,555 unique globals and 76
  unique instance IDs; repeat reads and telemetry remained responsive. Actual
  Electron UI loaded all global pages, read first-page fields on 64 instances,
  and cleared values on disconnect with no renderer errors. Arrays/objects were
  summaries, not dereferenced. Dwarf and mutation compatibility remain unverified.

### Deadlines, queue and fixtures

Read deadline: **250ms** from connection. Sampling deadline: **650ms** after a valid
request. Write deadline: **250ms**, with at most 250ms interruptible read-consumption
grace after the reply. The existing Node 1200ms response deadline is compatible.
Only one queued/dispatched request is retained; the callback rechecks expiry before
sampling. Queued disconnects/expiry are cancelled. A dispatched request remains the
single outstanding job until its callback finishes, even after the client times
out; later requests get a fresh `Inspector busy` error rather than growing a queue.

The worker owns all overlapped buffers until cancellation completes. Stop joins for
at most 1500ms per bridge and retains state on a failed join; jobs own their completion
events independently, so an in-flight callback never points to a worker's stack or
closed event. The DLL remains pinned. No blocking flush or forced thread kill occurs.

For client interop, start `build/inspector-transport-tests.exe --serve-synthetic`.
Its stdout readiness line begins `SYNTHETIC_INSPECTOR_READY`; its own PID identifies
the fixture pipe. It returns labelled fake globals/instances/properties at offset
zero and an empty final page for later offsets. Write a line to stdin to stop it.
This executable never loads YYTK, injects a DLL or accesses game state.

## Cheat Engine pipe (`RunnerCE-<pid>`)

A second, independent pipe `\\.\pipe\RunnerCE-<pid>` serves the Cheat Engine dissector
(`RE/cheatengine/runner_dissector.lua`). Same request grammar, sampler, deadlines, ACL and
remote rejection as the inspector; the editor's `RunnerInspector-<pid>` stays address-free.

* Frame: `uint32 LE length` + the same NDJSON object (CE pipe objects read fixed sizes).
* Reply adds `"addresses":true`; members add `kind` (raw RValue kind) and `address`
  (`"0x…"` live RValue slot from `StructGetMember`/`InternalGetYYVarRef`, `null` for
  builtins, which are `GetBuiltin` copies); instances add `address` (`CInstance*`).
* Still read-only: the pipe never writes. Cheat Engine edits/freezes the RValue itself.
  Slots live until the variable or instance is destroyed; refresh after room changes.
* Live check (DELTARUNE Ch2, 2026-10-09): 1,055/1,056 global slots matched kind+value via
  `ReadProcessMemory` (the miss was the ticking `time`), 54/54 instance member kinds.

## Scalar write pipe (`RunnerMutate-<pid>`, ROADMAP 13, Tier B)

A third independent pipe (and relay channel `mutate`) applies explicit scalar writes from
Runner Studio. Same ACL, remote rejection, single-flight queue, 650ms game-thread deadline and
pinned lifetime as the inspector; reads never depend on it. `RUNNER_EDITOR_WRITES=0` in the
game's environment disables it, and telemetry then omits `writeScalars`.

* Requests (one line, at most 2048 bytes; `ScalarWrite.hpp`). Free-text fields are `=` plus
  percent-encoding of every byte outside `[A-Za-z0-9._~-]`:
  `session` · `status <nonce> <requestId>` ·
  `write <nonce> <requestId> =<room> <global|instanceId> =<object> <dynamic|builtin> =<name> <type> =<expected> =<value>`.
  Malformed lines are dropped by the worker and never reach the game thread.
* `session` returns this process's random 128-bit nonce, `runnerType` and
  `writeScalars`/`writeBuiltins` (false for an unknown runner). Every write/status must
  carry it, so a restarted game or a reused PID refuses a stale editor session.
* Guards, in order, on the game thread (`ScalarWriter.cpp`): nonce; request ID dedupe
  (a repeated ID replays the recorded result and never writes twice); runner backend;
  current room equals the request's room; target re-resolved (`GetGlobalInstance`, or
  `GetInstanceObject` + `id` check + same object name); present value read and compared
  with the expected type **and** display text; writable metadata; strict parse of the new
  value for the field's own type (no type changes or coercion); write; readback on the same
  turn. The reply carries `before`, `after`, `matches` (readback equals the request; for a
  builtin `real`, also when it equals the request narrowed to float32, because CInstance stores
  `x`, `y`, `image_*`, `speed`… as float, e.g. 0.9 reads back `0.8999999761581421`) and
  `code` (`session`, `room`, `target`, `stale`, `readOnly`, `type`, `route`, `runner`,
  `readback`, `fault`, `busy`, `expired`, `timeout`, `notFound`).
* In scope: `real` (finite), `int32`, `int64` (exact), `bool`, `string` (UTF-8, at most 511
  bytes so it is comparable and readable back). Arrays, structs, pointers, references,
  undefined/null/unset stay read-only. Builtins with a setter route: `x y depth visible
  image_index image_speed image_xscale image_yscale image_angle image_alpha image_blend
  speed direction hspeed vspeed`; `id object_index persistent sprite_index` stay read-only.
  Inspector pages mark each row `readOnly:false` or `readOnly:true` plus `reason` only when
  this pipe runs (the Cheat Engine pipe stays read-only).
* Routes (`ScalarBackend`, chosen by `code_is_compiled()`): dynamic members use the runner's
  `variable_global_set` / `variable_instance_set`, builtins use YYTK `SetBuiltin`; reads use
  `GetInstanceMember` / `GetBuiltin`, exactly the inspector's sources. VM and YYC have
  separate backend classes (`vm/gml-variable`, `yyc/gml-variable`) that share this route
  today; a build that needs different handling overrides its class, not the transport.
* Outcomes: a request that expired before the game thread took it is `rejected/expired`
  (nothing written); one taken but not answered in time is `unknown/timeout`. The editor
  never resends a write: it asks `status` for the same request ID (the last 64 results are
  kept). An SEH fault during a write reports `unknown/fault` and disables writes.
* Synthetic coverage: `tests/scalar-write.cpp` (grammar, parsing, guard order against a fake
  engine), `tests/inspector-transport.cpp` (pipe and relay channel, expiry vs unknown),
  `tests/native-interop.cjs` (editor encoder against the production parser).
  **Live VM and YYC verification is tracked separately** (`LIVE_INSPECTOR_PLAN.md`).

## Source basis

* `modloader/yytk_plugin/source/ModuleMain.cpp`: established v5 callback and room reads.
* `modloader/yytk_probe/source/ModuleMain.cpp`: generic `EVENT_OBJECT_CALL` sampling,
  room-name API, isolated SEH guard.
* `external/YYToolkit/YYToolkit/source/YYTK/Shared`: actual public v5 headers.
* `external/YYToolkit/YYToolkit/source/ModuleMain.cpp`: automatic callback removal.
* `external/YYToolkit/YYToolkit/source/YYTK/Module Interface/MI.hpp`: callback dispatch.

No Dwarf game directory was inspected or modified by this component's work.

## Automation channel (ROADMAP 69, `t_20e08a21`)

`RunnerAuto-<pid>` is **off by default**. Enable it only with `[editor] automation=1` in
`mods\\modloader.ini`, or `RUNNER_AUTOMATION=1` before game launch. It uses the existing
current-user pipe ACL; under Wine/Proton it is relayed as `RUNNER-RELAY/1 <token> auto` over the
existing loopback/token relay. No network listener or second transport is introduced.

Every request is one UTF-8 newline line. Text/source fields are `=` followed by strict
percent-encoding. Begin with `session`; it returns a fresh 32-lowercase-hex nonce and clears every
previous enable/key state. All subsequent operations use `<nonce> <request-id>`; request IDs are at
most 64 `[A-Za-z0-9-]`. `enable ... input,eval` explicitly grants the two side-effecting abilities
for that nonce only. Nothing is persisted.

| op | form after nonce/id | result |
|---|---|---|
| `state` | none | PID, frame/fps, room/data folder, runner type, availability, queued/held keys and text hook state |
| `keys` | `key[:frames]`, `key+`, `key-`, or `_:frames` | runner `keyboard_key_press/release`, queued to max 256 actions; letters/digits, `vk_` names and `#1..255` are accepted |
| `wait` | `<1..120000 ms> <room|any> =<condition>` | reply at `met`, `timeout`, `roomChanged`, `gameExit`, or evaluation error; reports frame, elapsed time and last observed values |
| `text` | optional `=<substring>` | last completed draw frame: bounded text/x/y/font/order/function entries, `dropped`/`bounded` and `more` flags |
| `eval` | `expr|code global|<instance-id> =<source>` | GmlRuntime result (or compile/runtime error); requires `enable ... eval` |

Conditions are `room == name`, `instance_exists(name)` (optionally `!`), `global.name[index] <op>
literal`, `text contains string`, or `frames >= N`. Text is captured by the shared Aurie hook
facility around available `draw_text*` routines, double-buffered at `EVENT_FRAME`; values are only
accepted as known `VALUE_STRING` and UTF-8-cleaned. Each frame admits 2,000 entries / 256 KiB (512
bytes/item). Eval source is at most 16 KiB, a reply at most 1 MiB, and eval stops after an exception
that might have left the runner VM mid-unwind. All runner work, including requests and waits, runs
once per `EVENT_FRAME`; pipe/relay workers only parse, queue and await copied responses.

Synthetic coverage is `tests/automation-protocol.cpp`: grammar, nonce/enable, bounded key queue,
wait outcomes, text double buffering/bounds and eval are faked without game code. Live on DELTARUNE
(ROADMAP 69): headless `DR_HEADLESS=1 RUNNER_AUTOMATION=1 scripts/dr_game.sh start`, launcher
`keys z:3` twice opens Chapter 5, then `wait`, `text` and `eval` all answered.

Notes for clients:
- Every field after `=` must be one percent-encoded token (spaces included: `=frames%20%3E%3D%2030`).
  A line that does not parse is not answered: the pipe is closed with no reply.
- The `keys` log's `pressedFrames`/`heldFrames` are sampled at `EVENT_FRAME`, after the frame's
  steps. GameMaker has already cleared `keyboard_check_pressed` by then, so `pressedFrames` is
  normally 0 even when the game handled the press. `heldFrames > 0` shows that the runner saw the
  key down. Check the effect with `wait`/`text`.
- A held key spans frames: use `key:N` (N >= 2) for menus that poll in Step.
