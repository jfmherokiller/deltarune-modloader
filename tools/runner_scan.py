#!/usr/bin/env python3
"""Check a GameMaker game against the modloader's runner anchors (stdlib only).

    python3 tools/runner_scan.py <game dir or runner.exe> [...] [--json]
    python3 tools/runner_scan.py --sweep <library root> [...] [--json]

--sweep walks each root (depth <= 5) for GameMaker games: a data.win next to a Windows exe,
or a Windows exe that carries the data.win inside (GMS 1.x single-exe builds), and prints one
line per game with its runner family (FAMILIES below, docs/runner_families.md). Linux/macOS
builds (game.unx / game.ios) are listed but not analysed.

For each game: runner exe architecture (Aurie/YYToolkit and our version.dll are x64-only),
imports (VERSION.dll = our proxy can load), the anchor strings our resolvers search for
(runner_file_io.hpp, vm_hooks.hpp, ModHost), and the data.win header (bytecode version,
whether a CODE chunk exists: VM game; none: YYC), and the family's memory layout if one was
observed (MEMORY_LAYOUT; external trainers in RE/cheatengine find it live anyway). Counts of 1 mean the string anchor is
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

def datawin(path, offset=0):
    """Chunk list and GEN8 facts of a data.win (or of a FORM embedded in a file at offset)."""
    f = open(path, "rb")
    f.seek(offset)
    hdr = f.read(8)
    assert hdr[:4] == b"FORM"
    end = offset + 8 + struct.unpack("<I", hdr[4:])[0]
    chunks = []
    gen8 = None
    while f.tell() < end:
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


# Runner families, newest first, decided from data.win (bytecode, chunk set) and the exe's
# embedded runner version. docs/runner_families.md has the full matrix.
# PSEM/PSYS (2023.2+) are not a reliable marker: DELTARUNE's 2023.6-format data.win has none.
FAMILIES = [
    ("2024+", "UILR chunk, or a 2024.x+ version string in the exe (DEM)"),
    ("2022.8-2023", "FEAT chunk (2022.8+), no UILR (DELTARUNE)"),
    ("2.3-2022.6", "SEQN/TAGS/FEDS chunks (2.3+), no FEAT"),
    ("2.0-2.2", "bytecode 17 without the 2.3 chunks"),
    ("1.4", "bytecode <= 16 (GMS 1.x; UNDERTALE)"),
]

# Memory layout of each family as observed live (RE/cheatengine/gm_layout.py <pid> prints a running
# game's). Only the families with a local game are known; external tools calibrate the rest live.
MEMORY_LAYOUT = {
    "2024+": "variable map YYObjectBase+0x08, arrays +0x08/+0x24, CInstance object +0x88 (DEM 2024.14)",
    "2022.8-2023": "variable map YYObjectBase+0x48, arrays +0x90/+0xA4, CInstance object +0x90 (DELTARUNE)",
}


def family(dw, vers):
    """Family name for one game (see FAMILIES); dw = datawin() result or None."""
    if not dw:
        return "?"
    ch = set(dw["chunks"])
    if "UILR" in ch or any(v.startswith(("2024.", "2025.", "2026.")) for v in vers):
        return "2024+"
    if "FEAT" in ch:
        return "2022.8-2023"
    if ch & {"SEQN", "TAGS", "FEDS"}:
        return "2.3-2022.6"
    if (dw.get("bytecode_version") or 0) >= 17:
        return "2.0-2.2"
    return "1.4"


def embedded_form(path):
    """File offset of a data.win (FORM....GEN8) appended to an exe (PE overlay), or None.
    Reads only the headers and the first 1 MB of the overlay, so sweeps stay fast."""
    with open(path, "rb") as f:
        h = f.read(4096)
        if h[:2] != b"MZ":
            return None
        pe = struct.unpack_from("<I", h, 0x3C)[0]
        if pe + 24 > len(h) or h[pe:pe + 4] != b"PE\0\0":
            return None
        nsec = struct.unpack_from("<H", h, pe + 6)[0]
        so = pe + 24 + struct.unpack_from("<H", h, pe + 20)[0]
        end = 0
        for i in range(nsec):
            if so + 40 * i + 24 > len(h):
                return None
            rsz, raw = struct.unpack_from("<II", h, so + 40 * i + 16)
            end = max(end, raw + rsz)
        f.seek(end)
        tail = f.read(1 << 20)
    m = re.search(rb"FORM....GEN8", tail, re.S)
    return end + m.start() if m else None


def sweep(roots, as_json):
    import time
    rows, seen = [], set()
    for root in roots:
        root = os.path.abspath(root)
        base = root.rstrip(os.sep).count(os.sep)
        for dp, dns, fns in os.walk(root):
            if dp.count(os.sep) - base >= 5:
                dns[:] = []
            low = {f.lower(): f for f in fns}
            exes = [os.path.join(dp, f) for f in fns if f.lower().endswith(".exe")
                    and not re.search(r"(?i)unins|crash|setup|redist|vc_?redist|dxsetup", f)]
            dw, off = None, None
            if "data.win" in low:
                if not exes:
                    continue
                dw = os.path.join(dp, low["data.win"])
                exes.sort(key=os.path.getsize, reverse=True)
                exe = exes[0]
            elif "game.unx" in low or "game.ios" in low:
                rows.append({"dir": dp, "family": "?", "note": "non-Windows build ("
                             + ("game.unx" if "game.unx" in low else "game.ios") + ")"})
                continue
            else:
                # GMS 1.x single-exe packaging: data.win appended to the runner
                emb = [(e, embedded_form(e)) for e in exes if (1 << 20) < os.path.getsize(e) < (1 << 30)]
                emb = [x for x in emb if x[1] is not None]
                if not emb:
                    continue
                exe, off = emb[0]
                dw = exe
            if exe in seen:
                continue
            seen.add(exe)
            try:
                d, pi = pe_info(exe)
                dwi = datawin(dw, off or 0)
            except Exception as e:  # not a PE / truncated / odd layout
                rows.append({"dir": dp, "family": "?", "note": f"unreadable: {e!r}"})
                continue
            vers = sorted(set(m.decode() for m in re.findall(rb"\b20\d\d\.\d+\.\d+\.\d+\b", d)))[:4]
            rows.append({"dir": dp, "exe": os.path.basename(exe),
                         "arch": "x64" if pi["64bit"] else "x86",
                         "version_dll": any(i.lower() == "version.dll" for i in pi["imports"]),
                         "d3d": sorted({i.lower() for i in pi["imports"]
                                        if re.match(r"(?i)d3d(x)?(9|10|11|12)", i)}),
                         "timestamp": pi["timestamp"], "runner_version": vers,
                         "bytecode": dwi.get("bytecode_version"),
                         "kind": "VM" if dwi.get("CODE_chunk_bytes") else "YYC",
                         "embedded": off is not None, "family": family(dwi, vers),
                         "memory_layout": MEMORY_LAYOUT.get(family(dwi, vers))})
    if as_json:
        print(json.dumps(rows, indent=1))
        return
    for r in rows:
        if "exe" not in r:
            print(f"{r['family']:9} {r['dir']}  [{r['note']}]")
            continue
        y = time.strftime("%Y-%m", time.gmtime(r["timestamp"]))
        print(f"{r['family']:9} {r['arch']:4} {r['kind']:4} bc{r['bytecode']!s:3} {y} "
              f"{'VERSION.dll' if r['version_dll'] else 'no-VERSION':11} {','.join(r['d3d']) or '-':14} "
              f"{','.join(r['runner_version']) or '-':14} {r['dir']}/{r['exe']}"
              + (" (data.win in exe)" if r["embedded"] else ""))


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
    if args[0] == "--sweep":
        return sweep(args[1:], "--json" in sys.argv)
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
            fam = family(w, v["version_strings"])
            print(f"   data.win: bytecode {w.get('bytecode_version')}, {kind}, family {fam}")
            print(f"   memory layout: {MEMORY_LAYOUT.get(fam, 'not observed for this family (gm_layout.py <pid> finds it live)')}")
        for (s, n), why in zip(v["anchors"].items(), ANCHORS.values()):
            print(f"   {n:5}  {s[:58]:60} {why}")


if __name__ == "__main__":
    main()
