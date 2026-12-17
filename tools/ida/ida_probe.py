"""Generic headless IDA probe: string anchors, xrefs, decompilation, disassembly.

Usage (run on a COPY of the .i64; changes are discarded):
    cp --reflink=auto GAME.exe.i64 work.i64
    idat -A -S"tools/ida/ida_probe.py <commands.json> <out.txt>" -Llog.txt work.i64

commands.json is a list of command objects, executed in order; results go to out.txt:
    {"op": "str",  "text": "Fini\\n", "exact": true}   strings equal to / containing text,
                                                         with every code xref and its function
    {"op": "dec",  "ea": "0x401000"}                    Hex-Rays pseudocode of the function at ea
    {"op": "dis",  "ea": "0x401000", "n": 40}           n instructions of disassembly from ea
    {"op": "xref", "ea": "0x401000"}                    code/data xrefs to ea (with functions)
    {"op": "bytes","pattern": "E8 ?? ?? ?? ?? 8A D8"}   all hits of an IDA byte pattern in the image
    {"op": "dwords","ea": "0x401000", "n": 16}          n dwords at ea (data tables)
    {"op": "func", "ea": "0x401000"}                    function bounds/name/xref count
    {"op": "names","text": "CCode"}                     named addresses containing text (RTTI vtables)
    {"op": "insn", "regex": "\\+44h\\]", "lo": "4CB000", "hi": "4CE400"}
                                                        instructions matching a regex in a range
Addresses are hex strings without 0x (both forms parse). tools/ida/ida_run.sh does the copy/run/delete.
Written for the UNDERTALE (GMS 1.4, x86) static pass, RE/14_undertale_structures.md; works on
any database.
"""
import json
import idc
import idautils
import ida_auto
import ida_bytes
import ida_funcs
import ida_hexrays
import ida_ida
import ida_loader
import ida_nalt
import ida_search
import ida_ua

out_lines = []


def P(*a):
    out_lines.append(" ".join(str(x) for x in a))


def fname(ea):
    f = ida_funcs.get_func(ea)
    if not f:
        return "<nofunc>"
    return "%s@%08X" % (idc.get_func_name(f.start_ea), f.start_ea)


_strings = None


def all_strings():
    global _strings
    if _strings is None:
        s = idautils.Strings()
        s.setup(strtypes=[ida_nalt.STRTYPE_C, ida_nalt.STRTYPE_C_16], minlen=3)
        _strings = [(x.ea, str(x)) for x in s]
    return _strings


def op_str(c):
    text = c["text"]
    exact = c.get("exact", False)
    ends = c.get("endswith", False)
    hits = []
    for ea, s in all_strings():
        if (exact and s == text) or (ends and s.endswith(text)) or (not exact and not ends and text in s):
            hits.append((ea, s))
    P("== str %r exact=%s endswith=%s: %d string(s)" % (text, exact, ends, len(hits)))
    for ea, s in hits:
        refs = list(idautils.XrefsTo(ea))
        P("  string %08X %r  refs=%d" % (ea, s[:100], len(refs)))
        for r in refs:
            P("    ref from %08X in %s  insn: %s" % (r.frm, fname(r.frm), idc.generate_disasm_line(r.frm, 0)))


def op_dec(c):
    ea = int(c["ea"], 16)
    P("== dec %08X (%s)" % (ea, fname(ea)))
    try:
        cf = ida_hexrays.decompile(ea)
        txt = str(cf)
        lim = c.get("maxlines", 400)
        lines = txt.splitlines()
        for l in lines[:lim]:
            P("  " + l)
        if len(lines) > lim:
            P("  ... (%d more lines)" % (len(lines) - lim))
    except Exception as e:
        P("  decompile failed: %s" % e)


def op_dis(c):
    ea = int(c["ea"], 16)
    n = c.get("n", 40)
    P("== dis %08X (%s)" % (ea, fname(ea)))
    for _ in range(n):
        P("  %08X  %-24s %s" % (ea, ida_bytes.get_bytes(ea, idc.get_item_size(ea)).hex(" "), idc.generate_disasm_line(ea, 0)))
        ea = idc.next_head(ea, ida_ida.inf_get_max_ea())


def op_xref(c):
    ea = int(c["ea"], 16)
    refs = list(idautils.XrefsTo(ea))
    P("== xref %08X: %d" % (ea, len(refs)))
    for r in refs[: c.get("max", 60)]:
        P("  from %08X type=%d in %s : %s" % (r.frm, r.type, fname(r.frm), idc.generate_disasm_line(r.frm, 0)))


def op_bytes(c):
    pat = c["pattern"]
    lo, hi = ida_ida.inf_get_min_ea(), ida_ida.inf_get_max_ea()
    cp = ida_bytes.compiled_binpat_vec_t()
    ida_bytes.parse_binpat_str(cp, lo, pat, 16)
    hits = []
    ea = lo
    while True:
        r = ida_bytes.bin_search(ea, hi, cp, ida_bytes.BIN_SEARCH_FORWARD)
        ea = r[0] if isinstance(r, tuple) else r
        if ea == idc.BADADDR:
            break
        hits.append(ea)
        ea += 1
        if len(hits) > 200:
            break
    P("== bytes %r: %d hit(s)" % (pat, len(hits)))
    for h in hits[:50]:
        P("  %08X in %s : %s" % (h, fname(h), idc.generate_disasm_line(h, 0)))


def op_dwords(c):
    ea = int(c["ea"], 16)
    P("== dwords %08X" % ea)
    for i in range(c.get("n", 16)):
        v = ida_bytes.get_dword(ea + 4 * i)
        nm = idc.get_name(v) or ""
        P("  +%03X %08X %s %s" % (4 * i, v, nm, fname(v) if ida_funcs.get_func(v) else ""))


def op_func(c):
    ea = int(c["ea"], 16)
    f = ida_funcs.get_func(ea)
    if not f:
        P("== func %08X: none" % ea)
        return
    P("== func %08X: %s [%08X..%08X) size=%d callers=%d" % (
        ea, idc.get_func_name(f.start_ea), f.start_ea, f.end_ea, f.end_ea - f.start_ea,
        len(list(idautils.CodeRefsTo(f.start_ea, 0)))))


def op_names(c):
    """{"op":"names","text":"CCode"}: every named address whose name contains text."""
    hits = [(ea, n) for ea, n in idautils.Names() if c["text"] in n]
    P("== names %r: %d" % (c["text"], len(hits)))
    for ea, n in hits[: c.get("max", 40)]:
        P("  %08X %s  xrefs=%d" % (ea, n, len(list(idautils.XrefsTo(ea)))))


def op_insn(c):
    """{"op":"insn","regex":"call +dword ptr \\[e.x\\+44h\\]","lo":"401000","hi":"500000"}:
    instructions whose disassembly matches regex (slow on big ranges)."""
    import re
    rx = re.compile(c["regex"])
    lo = int(c.get("lo", "0"), 16) or ida_ida.inf_get_min_ea()
    hi = int(c.get("hi", "0"), 16) or ida_ida.inf_get_max_ea()
    n = 0
    P("== insn %r" % c["regex"])
    for f in idautils.Functions(lo, hi):
        for ea in idautils.FuncItems(f):
            d = idc.generate_disasm_line(ea, 0)
            if rx.search(d):
                P("  %08X in %s : %s" % (ea, fname(ea), d))
                n += 1
                if n >= c.get("max", 60):
                    return


OPS = {"names": op_names, "insn": op_insn, "str": op_str, "dec": op_dec, "dis": op_dis, "xref": op_xref, "bytes": op_bytes,
       "dwords": op_dwords, "func": op_func}


def main():
    ida_auto.auto_wait()
    ida_hexrays.init_hexrays_plugin()
    cmds_path, out_path = idc.ARGV[1], idc.ARGV[2]
    with open(cmds_path) as f:
        cmds = json.load(f)
    for c in cmds:
        try:
            OPS[c["op"]](c)
        except Exception as e:
            P("!! %r failed: %s" % (c, e))
    with open(out_path, "w") as f:
        f.write("\n".join(out_lines) + "\n")


main()
ida_loader.set_database_flag(ida_loader.DBFL_KILL)
idc.qexit(0)
