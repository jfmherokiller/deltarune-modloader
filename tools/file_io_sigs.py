#!/usr/bin/env python3
"""Locate the GameMaker runner's file-read path in a Windows x64 runner exe, without fixed RVAs.

Works on both the VM runner (DELTARUNE) and the YYC runner (Dwarf Eats Mountain, GM 2024.14).
Stdlib only, so it mirrors what a C++ resolver can do at run time (string scan, RIP-relative
LEA scan, E8 call scan, .pdata function bounds). Evidence and disassembly: RE/11_file_io.md.

    python3 tools/file_io_sigs.py <runner.exe> [--json]

Signatures and anchor strings come from modloader/include/runner_file_io.hpp, the C++ resolver
LooseMods runs in the game (one source for both); this tool applies the same rules offline.

Resolves:
  ReadEntireFile(path_utf8, u32* out_size) -> runner-allocated, NUL-terminated buffer (or NULL)
      anchor A (string): the only function that takes the address of a .rdata string ending in
          kLoadSaveSource AND contains kMarkerUtf8 (mov ecx, CP_UTF8) and kMarkerSetvbuf
      anchor B (bytes):  kSigReadEntireFile at function + kSigReadEntireFileOffset
      The two must agree.
  GM allocator: target of the E8 call right after ReadEntireFile's `lea rdx, <LoadSave.cpp>`.
  Read wrappers (kSigReadWrapper; converter + ReadEntireFile, 0x800-byte stack path):
      "sandbox" = converter references kSandboxMapperString (save-area mapper)
      "bundle"  = the other one (program/bundle directory)
  RunnerLoadGame: only function referencing kRunnerLoadGameString (loads data.win).
  Exists checks (kSigExistsWrapper; converter + FileExists(abs path)):
      ExistsBundle = bundle-converter one called from RunnerLoadGame; ExistsSandbox = the
      sandbox-converter one with the same FileExists.
  CodeListHead: the .data global loaded by a function referencing kCodeListString that some
      code also stores to (the CCode constructor).
  FOpen: function referencing "\\Files\\IO\\LoadSaveFOpen.cpp" that calls both wrappers
      (backs file_text_open_read / file_bin_open / ini_open / json/csv loads).
  Built-ins: the registration pairs `lea rdx, fn ; ... ; lea rcx, "name"`.
"""
import ast
import bisect
import json
import os
import re
import struct
import sys

HEADER = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "modloader", "include",
                      "runner_file_io.hpp")


def load_constants(path=HEADER):
    """`constexpr char kX[] = "...";` and `constexpr int kX = N, kY = M;` from the C++ header."""
    out = {}
    for line in open(path, encoding="utf-8"):
        m = re.match(r'\s*constexpr char (k\w+)\[\] = ("(?:[^"\\]|\\.)*");', line)
        if m:
            out[m.group(1)] = ast.literal_eval(m.group(2))
            continue
        m = re.match(r"\s*constexpr int (.*);", line)
        if m:
            for part in m.group(1).split(","):
                k, v = part.split("=")
                out[k.strip()] = int(v.strip(), 0)
    return out


C = load_constants()

BUILTINS = ["file_text_open_read", "file_bin_open", "buffer_load", "buffer_load_async",
            "sprite_add", "sprite_replace", "audio_create_stream", "font_add", "ini_open",
            "file_exists", "file_copy", "json_parse", "load_csv"]


def pattern(sig):
    return re.compile(b"".join(b"." if t == "??" else re.escape(bytes([int(t, 16)]))
                               for t in sig.split()), re.S)


class Image:
    def __init__(self, path):
        raw = open(path, "rb").read()
        pe = struct.unpack_from("<I", raw, 0x3C)[0]
        nsec = struct.unpack_from("<H", raw, pe + 6)[0]
        optsz = struct.unpack_from("<H", raw, pe + 20)[0]
        opt = pe + 24
        size = struct.unpack_from("<I", raw, opt + 56)[0]
        self.img = bytearray(size)
        self.img[:0x1000] = raw[:0x1000]
        self.secs = {}
        for i in range(nsec):
            o = opt + optsz + 40 * i
            name = raw[o:o + 8].rstrip(b"\0").decode()
            vsz, va, rsz, rptr = struct.unpack_from("<IIII", raw, o + 8)
            n = min(vsz or rsz, rsz)
            self.img[va:va + n] = raw[rptr:rptr + n]
            self.secs[name] = (va, va + vsz)
        exc_rva, exc_sz = struct.unpack_from("<II", raw, opt + 112 + 3 * 8)
        ents = sorted(struct.unpack_from("<III", self.img, exc_rva + 12 * i)
                      for i in range(exc_sz // 12))
        self.funcs = [(b, e) for b, e, _ in ents]
        self.unwind = {b: u for b, _, u in ents}
        self.starts = [b for b, _ in self.funcs]
        self._lea = self._e8 = None

    def sec(self, name):
        return self.secs[name]

    def func_of(self, rva):
        """.pdata chunk (begin, end) containing rva (C++: image::ChunkOf)."""
        k = bisect.bisect_right(self.starts, rva) - 1
        if k >= 0 and self.funcs[k][0] <= rva < self.funcs[k][1]:
            return self.funcs[k]
        return None

    def start_of(self, rva):
        """function start, following chained unwind info (C++: image::FunctionStart)."""
        f = self.func_of(rva)
        if not f:
            return None
        b, u = f[0], self.unwind[f[0]]
        while self.img[u] >> 3 & 4:   # UNW_FLAG_CHAININFO
            codes = (self.img[u + 2] + 1) & ~1
            b, _, u = struct.unpack_from("<III", self.img, u + 4 + codes * 2)
        return b

    def call(self, site):
        """target of an E8 call at site, else None."""
        if self.img[site] != 0xE8:
            return None
        return site + 5 + struct.unpack_from("<i", self.img, site + 1)[0]

    def body(self, f):
        return bytes(self.img[f[0]:f[1]])

    def find(self, rx, sec=".text"):
        lo, hi = self.sec(sec)
        return [m.start() for m in rx.finditer(self.img, lo, hi)]  # pos/endpos keep absolute offsets

    def strings_ending(self, suffix, sec=".rdata"):
        """start RVAs of NUL-terminated strings in `sec` that end with `suffix`."""
        lo, hi = self.sec(sec)
        out, i = [], self.img.find(suffix + b"\0", lo, hi)
        while i != -1:
            out.append(self.img.rfind(b"\0", lo, i) + 1)
            i = self.img.find(suffix + b"\0", i + 1, hi)
        return out

    @property
    def lea(self):
        """target -> [site] for REX.W(R) 8D /r with RIP-relative ModRM."""
        if self._lea is None:
            lo, hi = self.sec(".text")
            self._lea = {}
            for m in re.finditer(rb"[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]", self.img[lo:hi]):
                s = lo + m.start()
                self._lea.setdefault(s + 7 + struct.unpack_from("<i", self.img, s + 3)[0], []).append(s)
        return self._lea

    @property
    def e8(self):
        if self._e8 is None:
            lo, hi = self.sec(".text")
            self._e8 = {}
            for m in re.finditer(rb"\xe8", self.img[lo:hi - 5]):
                s = lo + m.start()
                self._e8.setdefault(s + 5 + struct.unpack_from("<i", self.img, s + 1)[0], []).append(s)
        return self._e8

    def find_in(self, rx, f):
        return rx.search(self.img, f[0], f[1]) is not None

    def stored_to(self, g):
        """some `mov [rip+disp], r64` in .text writes g (C++: image::IsStoredTo)."""
        if not hasattr(self, "_st"):
            lo, hi = self.sec(".text")
            self._st = set()
            for m in re.finditer(rb"[\x48\x4c]\x89[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]", self.img[lo:hi]):
                s = lo + m.start()
                self._st.add(s + 7 + struct.unpack_from("<i", self.img, s + 3)[0])
        return g in self._st

    def funcs_referencing(self, str_rva):
        return sorted({self.func_of(s) for s in self.lea.get(str_rva, []) if self.func_of(s)})

    def callers(self, fn):
        return sorted({self.func_of(s) for s in self.e8.get(fn, []) if self.func_of(s)})

    def call_targets(self, f):
        b = self.body(f)
        return [f[0] + i + 5 + struct.unpack_from("<i", b, i + 1)[0]
                for i in range(len(b) - 4) if b[i] == 0xE8]


def strings_exact(im, text):
    return [s for s in im.strings_ending(text) if bytes(im.img[s:s + len(text) + 1]) == text + b"\0"]


def functions_referencing(im, strs):
    """distinct function starts with a RIP-relative LEA of one of strs (C++: FunctionsOf(LeaSites))."""
    out = []
    for s in strs:
        for site in im.lea.get(s, []):
            f = im.start_of(site)
            if f is not None and f not in out:
                out.append(f)
    return out


def resolve(path):
    im = Image(path)
    r = {"exe": path.replace("\\", "/").split("/")[-1]}

    # --- ReadEntireFile, anchor B (byte signature)
    hits = im.find(pattern(C["kSigReadEntireFile"]))
    r["ReadEntireFile_by_sig"] = [hex(h - C["kSigReadEntireFileOffset"]) for h in hits]
    by_sig = hits[0] - C["kSigReadEntireFileOffset"] if len(hits) == 1 else None
    if by_sig is not None and im.start_of(hits[0]) != by_sig:
        by_sig = None
    # --- anchor A (string + body markers)
    loadsave = im.strings_ending(C["kLoadSaveSource"].encode())
    marked = []
    for s in loadsave:
        for site in im.lea.get(s, []):
            f = im.func_of(site)
            if f and im.find_in(pattern(C["kMarkerUtf8"]), f) and im.find_in(pattern(C["kMarkerSetvbuf"]), f):
                marked.append(site)
    by_string = []
    for site in marked:
        if im.start_of(site) not in by_string:
            by_string.append(im.start_of(site))
    r["ReadEntireFile_by_string"] = [hex(f) for f in by_string]
    rer = by_sig if by_sig is not None and by_string == [by_sig] else None
    r["ReadEntireFile"] = hex(rer) if rer is not None else None
    if rer is None:
        return r

    # --- allocator: first E8 after `lea rdx, <LoadSave.cpp>` inside ReadEntireFile
    for site in marked:
        if im.start_of(site) != rer:
            continue
        for k in range(site + 7, site + 40):
            if im.img[k] == 0xE8:
                t = im.call(k)
                if im.start_of(t) == t:
                    r["GmAlloc"] = hex(t)
                    r["GmAlloc_line_arg"] = struct.unpack_from("<I", im.img, k - 4)[0]
                break
        break

    # --- read wrappers -> converters
    mapper = functions_referencing(im, strings_exact(im, C["kSandboxMapperString"].encode()))
    mapper = mapper[0] if len(mapper) == 1 else None
    wr = {}
    for w in im.find(pattern(C["kSigReadWrapper"])):
        if im.call(w + C["kReadWrapperReadCall"]) != rer:
            continue
        conv = im.call(w + C["kReadWrapperConvCall"])
        kind = "sandbox" if conv == mapper else "bundle"
        wr.setdefault(kind, []).append({"wrapper": hex(w), "converter": hex(conv)})
    r["wrappers"] = wr
    r["ReadEntireFile_callers"] = [hex(c[0]) for c in im.callers(rer)]
    wset = {int(w["wrapper"], 16) for v in wr.values() for w in v}
    conv = {k: {int(w["converter"], 16) for w in v} for k, v in wr.items()}

    # --- RunnerLoadGame (data.win)
    rlg = functions_referencing(im, strings_exact(im, C["kRunnerLoadGameString"].encode()))
    r["RunnerLoadGame"] = [hex(g) for g in rlg]
    r["RunnerLoadGame_calls_wrappers"] = [any(im.start_of(s) == g for w in wset for s in im.e8.get(w, []))
                                          for g in rlg]

    # --- exists checks -> FileExists
    if len(rlg) == 1 and len(conv.get("bundle", ())) == 1 and len(conv.get("sandbox", ())) == 1:
        (bconv,), (sconv,) = conv["bundle"], conv["sandbox"]
        ex = im.find(pattern(C["kSigExistsWrapper"]))
        eb = [w for w in ex if im.call(w + C["kExistsWrapperConvCall"]) == bconv
              and any(im.start_of(s) == rlg[0] for s in im.e8.get(w, []))]
        if len(eb) == 1:
            fe = im.call(eb[0] + C["kExistsWrapperInnerCall"])
            es = [w for w in ex if im.call(w + C["kExistsWrapperConvCall"]) == sconv
                  and im.call(w + C["kExistsWrapperInnerCall"]) == fe]
            r["ExistsBundle"] = hex(eb[0])
            r["ExistsSandbox"] = [hex(w) for w in es]
            r["FileExists"] = hex(fe) if es and im.start_of(fe) == fe else None

    # --- CCode list head
    stored = []
    dlo, dhi = im.sec(".data")
    for f in functions_referencing(im, strings_exact(im, C["kCodeListString"].encode())):
        b, e = im.func_of(f)
        for i in range(b, e - 6):
            if im.img[i] in (0x48, 0x4C) and im.img[i + 1] == 0x8B and (im.img[i + 2] & 0xC7) == 5:
                g = i + 7 + struct.unpack_from("<i", im.img, i + 3)[0]
                if dlo <= g < dhi and g not in stored and im.stored_to(g):
                    stored.append(g)
    r["CodeListHead"] = hex(stored[0]) if len(stored) == 1 else [hex(g) for g in stored]

    # --- FOpen
    fo = []
    for s in im.strings_ending(b"\\Files\\IO\\LoadSaveFOpen.cpp"):
        for g in im.funcs_referencing(s):
            if len(wset & set(im.call_targets(g))) >= 2:
                fo.append(hex(g[0]))
    r["FOpen"] = fo

    # --- built-in registration pairs
    bi = {}
    for n in BUILTINS:
        for s in im.strings_ending(n.encode()):
            if bytes(im.img[s:s + len(n) + 1]) != n.encode() + b"\0":
                continue
            for site in im.lea.get(s, []):
                if im.img[site:site + 3] != b"\x48\x8d\x0d":
                    continue
                for k in range(site - 1, site - 0x20, -1):
                    if im.img[k:k + 3] == b"\x48\x8d\x15":
                        t = k + 7 + struct.unpack_from("<i", im.img, k + 3)[0]
                        g = im.func_of(t)
                        if g and g[0] == t:
                            bi[n] = hex(t)
                        break
                if n in bi:
                    break
    r["builtins"] = bi
    return r


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    res = resolve(sys.argv[1])
    if "--json" in sys.argv:
        print(json.dumps(res, indent=1))
    else:
        for k, v in res.items():
            print(f"{k:32} {v}")
