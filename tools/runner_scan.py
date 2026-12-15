#!/usr/bin/env python3
"""Check a GameMaker game against the modloader's runner anchors (stdlib only).

    python3 tools/runner_scan.py <game dir or runner.exe> [...] [--json]

For each game: runner exe architecture (Aurie/YYToolkit and our version.dll are x64-only),
imports (VERSION.dll = our proxy can load), the anchor strings our resolvers search for
(runner_file_io.hpp, vm_hooks.hpp, ModHost), and the data.win header (bytecode version,
whether a CODE chunk exists: VM game; none: YYC). Counts of 1 mean the string anchor is
usable; byte signatures are x64 code and are not checked here (tools/file_io_sigs.py does).
"""
import glob, json, os, re, struct, sys

# anchor strings our resolvers rely on (file -> purpose)
ANCHORS = {
    b"\\Files\\IO\\Win32\\LoadSave.cpp": "LooseMods ReadEntireFile (runner_file_io.hpp)",
    b"\\Files\\IO\\LoadSaveFOpen.cpp": "FOpen (file_io_sigs.py)",
    b"Error! not allowing file operation with filename '%s'.\n": "ModHost sandbox mapper (GM 2.x+)",
    b"Error! not allowing save with filename '%s'": "sandbox message, GMS 1.4 wording",
    b"not in bundle": "RunnerLoadGame",
    b"%d code buffers added (%d)\n": "CodeListHead",
    b"Fini\n": "ModHost Register_AllBuiltinFunctions",
    b"Function_Add being called twice for the same function name %s": "Function_Add",
    b"DoCall :: Execution Engine type error": "VM DoCall (vm_hooks.hpp)",
    b"script call = %s\n": "VM_PushFrame / script call (vm_hooks.hpp)",
    b"script = %s\n": "VM_Exec (vm_hooks.hpp)",
    b"room_goto": "builtin name (registration pairs)",
    b"audio_create_stream": "LooseMods .ogg override hook",
    b"@@GlobalScope@@": "YYTK global-scope instance",
    b"gml_Script_": "script-name prefix",
}

def pe_info(path):
    d = open(path, "rb").read()
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    mach = struct.unpack_from("<H", d, pe + 4)[0]
    magic = struct.unpack_from("<H", d, pe + 24)[0]
    is64 = magic == 0x20B
    nsec = struct.unpack_from("<H", d, pe + 6)[0]
    optsz = struct.unpack_from("<H", d, pe + 20)[0]
    secs = []
    so = pe + 24 + optsz
    for i in range(nsec):
        name = d[so + 40*i: so + 40*i + 8].rstrip(b"\0").decode()
        vsz, va, rsz, raw = struct.unpack_from("<IIII", d, so + 40*i + 8)
        secs.append((name, va, vsz, raw, rsz))
    def rva2off(rva):
        for n, va, vsz, raw, rsz in secs:
            if va <= rva < va + max(vsz, rsz):
                return rva - va + raw
    ddoff = pe + 24 + (112 if is64 else 96)
    imp_rva = struct.unpack_from("<I", d, ddoff + 8)[0]
    dlls = []
    o = rva2off(imp_rva)
    while o:
        name_rva = struct.unpack_from("<I", d, o + 12)[0]
        if not name_rva:
            break
        no = rva2off(name_rva)
        dlls.append(d[no:d.index(b"\0", no)].decode())
        o += 20
    ts = struct.unpack_from("<I", d, pe + 8)[0]
    return d, {"machine": hex(mach), "64bit": is64, "imports": dlls, "timestamp": ts,
               "size": len(d), "sections": [s[0] for s in secs]}

def datawin(path):
    f = open(path, "rb")
    hdr = f.read(8)
    assert hdr[:4] == b"FORM"
    chunks = []
    gen8 = None
    while True:
        h = f.read(8)
        if len(h) < 8:
            break
        name, size = h[:4].decode(), struct.unpack("<I", h[4:])[0]
        start = f.tell()
        if name == "GEN8":
            g = f.read(min(size, 0x60))
            gen8 = g
        chunks.append((name, size))
        f.seek(start + size)
    info = {"chunks": [c[0] for c in chunks]}
    if gen8:
        info["bytecode_version"] = gen8[1]
        info["gm_version_GEN8"] = struct.unpack_from("<IIII", gen8, 0x2C)
    code = dict(chunks).get("CODE")
    info["CODE_chunk_bytes"] = code
    return info


def find(arg):
    if os.path.isfile(arg):
        d = os.path.dirname(arg)
        return arg, os.path.join(d, "data.win")
    exes = [e for e in glob.glob(os.path.join(arg, "*.exe")) if "unins" not in e.lower()]
    exes.sort(key=os.path.getsize, reverse=True)
    return exes[0], os.path.join(arg, "data.win")


def main():
    args = [a for a in sys.argv[1:] if a != "--json"]
    if not args:
        sys.exit(__doc__)
    out = {}
    for a in args:
        exe, dw = find(a)
        d, pi = pe_info(exe)
        hits = {s.decode(errors="replace").replace("\n", "\\n"): d.count(s) for s in ANCHORS}
        vers = sorted(set(m.decode() for m in re.findall(rb"\b20\d\d\.\d+\.\d+\.\d+\b", d)))[:4]
        out[exe] = {"exe": pi, "anchors": hits, "version_strings": vers,
                    "data.win": datawin(dw) if os.path.exists(dw) else None}
    if "--json" in sys.argv:
        print(json.dumps(out, indent=1, default=str))
        return
    for exe, v in out.items():
        e, w = v["exe"], v["data.win"] or {}
        print(f"== {exe}")
        print(f"   {'x64' if e['64bit'] else 'x86 (32-bit)'}, VERSION.dll import: "
              f"{'yes' if any(i.lower() == 'version.dll' for i in e['imports']) else 'no'}, "
              f"runner version: {', '.join(v['version_strings']) or 'not embedded'}")
        if w:
            kind = "VM (CODE chunk)" if w.get("CODE_chunk_bytes") else "YYC (no CODE chunk)"
            print(f"   data.win: bytecode {w.get('bytecode_version')}, {kind}")
        for (s, n), why in zip(v["anchors"].items(), ANCHORS.values()):
            print(f"   {n:5}  {s[:58]:60} {why}")


if __name__ == "__main__":
    main()
