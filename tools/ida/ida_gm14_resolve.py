"""Resolve the GameMaker 1.4 (x86) runner pieces our modloader layers need, by anchors only.

Usage (on a COPY of the database; see tools/ida/ida_run.sh):
    tools/ida/ida_run.sh UNDERTALE.exe.i64 tools/ida/ida_gm14_resolve.py <out.txt>

No hardcoded addresses: every result comes from a string anchor (absolute `push/mov imm32`
reference on x86), a byte pattern, an RTTI vtable name or a data-table scan, i.e. the same
steps an in-process x86 resolver would take. Prints one line per item:
    <item> <address> <how found> <anchor count>
and the YYToolkit Zeus-x86 pattern checks. Written for RE/14_undertale_structures.md.
"""
import idc
import idautils
import ida_auto
import ida_bytes
import ida_funcs
import ida_ida
import ida_loader
import ida_nalt
import ida_segment
import ida_ua

out = []


def P(s):
    out.append(s)


_strs = None


def strings():
    global _strs
    if _strs is None:
        s = idautils.Strings()
        s.setup(strtypes=[ida_nalt.STRTYPE_C, ida_nalt.STRTYPE_C_16], minlen=3)
        _strs = [(x.ea, str(x)) for x in s]
    return _strs


def find_str(text, mode="exact"):
    if mode == "exact":
        return [ea for ea, s in strings() if s == text]
    if mode == "end":
        return [ea for ea, s in strings() if s.endswith(text)]
    return [ea for ea, s in strings() if text in s]


def func_start(ea):
    f = ida_funcs.get_func(ea)
    return f.start_ea if f else None


def refs_funcs(str_eas):
    fs = []
    for s in str_eas:
        for r in idautils.XrefsTo(s):
            f = func_start(r.frm)
            if f is not None and f not in fs:
                fs.append(f)
    return fs


def by_string(text, mode="exact"):
    s = find_str(text, mode)
    fs = refs_funcs(s)
    return (fs[0] if len(fs) == 1 else None), len(s), len(fs)


def pattern(pat):
    lo, hi = ida_ida.inf_get_min_ea(), ida_ida.inf_get_max_ea()
    cp = ida_bytes.compiled_binpat_vec_t()
    ida_bytes.parse_binpat_str(cp, lo, pat, 16)
    hits, ea = [], lo
    while True:
        r = ida_bytes.bin_search(ea, hi, cp, ida_bytes.BIN_SEARCH_FORWARD)
        ea = r[0] if isinstance(r, tuple) else r
        if ea == idc.BADADDR:
            return hits
        hits.append(ea)
        ea += 1


def call_target(ea):
    return ea + 5 + ida_bytes.get_dword(ea + 1) - (1 << 32 if ida_bytes.get_dword(ea + 1) & 0x80000000 else 0) \
        if ida_bytes.get_byte(ea) == 0xE8 else None


def insns(f):
    fn = ida_funcs.get_func(f)
    return list(idautils.FuncItems(fn.start_ea)) if fn else []


def first_call_after(ea, limit=64):
    end = ea + limit
    while ea < end:
        ea = idc.next_head(ea, end)
        if ea == idc.BADADDR:
            return None
        if idc.print_insn_mnem(ea) == "call" and idc.get_operand_type(ea, 0) == idc.o_near:
            return idc.get_operand_value(ea, 0)
    return None


text_seg = ida_segment.get_segm_by_name(".text")


def in_text(v):
    return text_seg and text_seg.start_ea <= v < text_seg.end_ea


def H(v):
    return "%08X" % v if isinstance(v, int) else "-"


res = {}


def R(item, ea, how, count=""):
    res[item] = ea
    P("%-28s %-9s %s %s" % (item, H(ea), how, count))


def main():
    ida_auto.auto_wait()
    path = idc.ARGV[1]
    P("# GM 1.4 x86 runner resolve (image base %08X)" % ida_nalt.get_imagebase())

    # --- VM
    f, ns, nf = by_string("script call = %s\n")
    R("VM_PushFrame", f, 'only referrer of "script call = %s\\n"', "(strings %d, funcs %d)" % (ns, nf))
    f, ns, nf = by_string("script = %s\n")
    R("VM::Exec", f, 'only referrer of "script = %s\\n"', "(strings %d, funcs %d)" % (ns, nf))
    f, ns, nf = by_string("DoCall :: Execution Engine type error")
    R("DoCall", f, "only referrer of the DoCall error string", "(strings %d, funcs %d)" % (ns, nf))

    # opcode table: 32 dwords into .text with [0x19] == DoCall
    tables = []
    if res["DoCall"]:
        for r in idautils.XrefsTo(res["DoCall"]):
            for base in range(r.frm - 0x19 * 4, r.frm + 4, 4):
                vals = [ida_bytes.get_dword(base + 4 * i) for i in range(32)]
                if vals[0x19] == res["DoCall"] and all(in_text(v) for v in vals) and base not in tables:
                    tables.append(base)
    R("g_VMOpHandlers[32]", tables[0] if len(tables) == 1 else None, "32 .text dwords with [0x19]==DoCall", "(tables %d)" % len(tables))
    if len(tables) == 1:
        t = tables[0]
        R("op ret (0x1C)", ida_bytes.get_dword(t + 0x70), "table entry 0x1C")
        R("op exit (0x1D)", ida_bytes.get_dword(t + 0x74), "table entry 0x1D")
        ex = ida_bytes.get_dword(t + 0x74)
        R("VM_PopFrame", first_call_after(ex, 0x40), "first call in the exit handler")
        P("  entry 0x1E == 0x1F: %s" % (ida_bytes.get_dword(t + 0x78) == ida_bytes.get_dword(t + 0x7C)))

    # fast script call handler -> Script_Data -> script array
    hits = pattern("05 60 79 FE FF 50 E8")  # add eax,-100000; push eax; call Script_Data
    tg = sorted({call_target(h + 6) for h in hits})
    R("Script_Data", tg[0] if len(tg) == 1 else None, "call after 'add eax,-100000; push eax'", "(hits %d, targets %d)" % (len(hits), len(tg)))
    if len(tg) == 1:
        for ea in insns(tg[0]):
            if idc.print_insn_mnem(ea) == "mov" and idc.get_operand_type(ea, 1) == idc.o_mem:
                R("g_ScriptArray (CScript**)", idc.get_operand_value(ea, 1), "first mov reg,[mem] in Script_Data")
                break

    # --- Code_Execute (YYTK FindCodeExecutionHookpoint)
    hits = pattern("E8 ?? ?? ?? ?? 8A D8 83 C4 14")
    tg = [call_target(h) for h in hits]
    calls_exec = [t for t in set(tg) if res["VM::Exec"] and any(
        call_target(ea) == res["VM::Exec"] for ea in insns(t))]
    R("Code_Execute", calls_exec[0] if len(calls_exec) == 1 else None,
      "YYTK pattern E8 ?? ?? ?? ?? 8A D8 83 C4 14, target that calls VM::Exec",
      "(hits %d, targets %s)" % (len(hits), ",".join(H(t) for t in tg)))

    # --- CCode list via RTTI vtable writers
    vt = idc.get_name_ea_simple("??_7CCode@@6B@")
    writers = [func_start(r.frm) for r in idautils.XrefsTo(vt)] if vt != idc.BADADDR else []
    head = None
    for w in writers:
        stored = {}
        for ea in insns(w):
            if idc.print_insn_mnem(ea) == "mov" and idc.get_operand_type(ea, 0) == idc.o_mem:
                stored[idc.get_operand_value(ea, 0)] = stored.get(idc.get_operand_value(ea, 0), 0) + 1
        if stored:
            head = max(stored, key=stored.get)
            R("CCode ctor", w, "writer of ??_7CCode@@6B@ that stores a global", "(vtable writers %d)" % len(writers))
            break
    R("g_CCodeListHead", head, "global most often stored in the CCode ctor")

    # --- built-ins
    f, ns, nf = by_string("\\Code\\Code_Function.cpp", "end")
    R("Function_Add", f, "only referrer of ...\\Code\\Code_Function.cpp", "(strings %d, funcs %d)" % (ns, nf))
    if f:
        for ea in insns(f):
            if idc.print_insn_mnem(ea) == "push" and idc.get_operand_type(ea, 0) == idc.o_imm and \
                    not in_text(idc.get_operand_value(ea, 0)):
                v = idc.get_operand_value(ea, 0)
                if ida_segment.getseg(v) and idc.get_str_type(v) is None:
                    R("the_functions (ptr)", v, "push offset <array ptr> (realloc arg) in Function_Add; count at +4, capacity +8")
                    break
    f, ns, nf = by_string("Fini\n")
    R("Register_AllBuiltins", f, 'only referrer of "Fini\\n"', "(strings %d, funcs %d)" % (ns, nf))
    f, ns, nf = by_string("INTERNAL ERROR: Adding too many variables")
    R("Variable_BuiltIn_Add", f, "only referrer of the 'too many variables' string", "(strings %d, funcs %d)" % (ns, nf))
    if f:
        for ea in insns(f):
            if idc.print_insn_mnem(ea) == "lea" and idc.get_operand_type(ea, 1) in (idc.o_displ, idc.o_mem):
                R("builtin var table", idc.get_operand_value(ea, 1), "first lea in Variable_BuiltIn_Add (16-byte entries)")
                break
        ea0 = insns(f)[0]
        if idc.print_insn_mnem(ea0) == "mov" and idc.get_operand_type(ea0, 1) == idc.o_mem:
            R("builtin var count", idc.get_operand_value(ea0, 1), "first insn mov eax,[count]")
    f, ns, nf = by_string("code_is_compiled")
    P("  code_is_compiled string: %d" % ns)

    # --- file IO
    loadsave = find_str("\\Files\\IO\\Win32\\LoadSave.cpp", "end")
    cands = []
    for f in refs_funcs(loadsave):
        dis = [idc.generate_disasm_line(ea, 0) for ea in insns(f)]
        if any("0FDE9h" in d for d in dis) and any("8000h" in d for d in dis):
            cands.append(f)
    R("ReadEntireFile", cands[0] if len(cands) == 1 else None, "LoadSave.cpp referrer with CP_UTF8 + setvbuf 8000h",
      "(referrers %d, marked %d)" % (len(refs_funcs(loadsave)), len(cands)))
    if len(cands) == 1:
        for r in idautils.XrefsTo(loadsave[0]):
            if func_start(r.frm) == cands[0]:
                R("MemoryManager::Alloc", first_call_after(r.frm, 16), "call right after the LoadSave.cpp push")
    f, ns, nf = by_string("Error! not allowing save with filename '%s'\n")
    R("SaveFileName mapper", f, "only referrer of the 1.4 'not allowing save' string", "(strings %d, funcs %d)" % (ns, nf))
    f, ns, nf = by_string("RunnerLoadGame: %s\n")
    R("RunnerLoadGame", f, 'only referrer of "RunnerLoadGame: %s\\n"', "(strings %d, funcs %d)" % (ns, nf))
    wide = pattern("64 00 61 00 74 00 61 00 2E 00 77 00 69 00 6E 00 00 00")
    P("  UTF-16 'data.win' literals: %d (%s)" % (len(wide), ",".join(H(w) for w in wide)))
    f, ns, nf = by_string("-game")
    R("command line parser", f, 'only referrer of "-game"', "(strings %d, funcs %d)" % (ns, nf))

    # --- D3D9
    f, ns, nf = by_string("Creating D3D device - ARGB=32bit, D24S8", "sub")
    R("GR_D3D CreateDevice fn", f, "referrer of 'Creating D3D device - ... D24S8'", "(strings %d, funcs %d)" % (ns, nf))
    dev = None
    if f:
        # ppReturnedDeviceInterface is a pushed global; the device global is the most-referenced one
        best = 0
        for ea in insns(f):
            if idc.print_insn_mnem(ea) == "push" and idc.get_operand_type(ea, 0) == idc.o_imm:
                v = idc.get_operand_value(ea, 0)
                if ida_segment.getseg(v) and not in_text(v) and idc.get_str_type(v) is None:
                    n = len(list(idautils.XrefsTo(v)))
                    if n > best:
                        best, dev = n, v
    R("g_pD3DDevice", dev, "most-referenced global pushed in the CreateDevice fn (ppDevice)")
    pres = []
    if dev:
        for r in idautils.XrefsTo(dev):
            fs = func_start(r.frm)
            if fs and fs not in pres and any("+44h]" in idc.generate_disasm_line(ea, 0) for ea in insns(fs)) \
                    and ida_funcs.get_func(fs).size() < 0x40:
                pres.append(fs)
    R("Present wrapper", pres[0] if len(pres) == 1 else None, "small device user calling vtbl+44h", "(candidates %d)" % len(pres))

    # --- YYToolkit Zeus-x86 checks
    P("")
    P("# Zeus-x86 pattern checks")
    P("FindRunnerInterfaceHookpoint '85 C0 0F 88 ?? ?? ?? ?? 50 E8 ?? ?? ?? ?? C7': %d hit(s)" % len(pattern("85 C0 0F 88 ?? ?? ?? ?? 50 E8 ?? ?? ?? ?? C7")))
    P("  YYExtensionInitialise strings: %d" % len(find_str("YYExtensionInitialise", "sub")))
    P("FindCodeExecutionHookpoint 'E8 ?? ?? ?? ?? 8A D8 83 C4 14': %d hit(s)" % len(pattern("E8 ?? ?? ?? ?? 8A D8 83 C4 14")))
    P("YYC::GetBuiltinInformation '3D F4 01 00 00 75 ??': %d hit(s)" % len(pattern("3D F4 01 00 00 75")))
    P("VM::GetBuiltinInformation 'F4 01 00 00 75 ??': %d hit(s)" % len(pattern("F4 01 00 00 75")))
    P("FindScriptData needs '@@CopyStatic@@': %d string(s)" % len(find_str("@@CopyStatic@@")))
    P("FindErrorSuppressionVariable needs 'is_nan': %d string(s)" % len(find_str("is_nan")))
    for nm in ("room_instance_clear", "array_equals"):
        P("%s strings: %d" % (nm, len(find_str(nm))))

    with open(path, "w") as fh:
        fh.write("\n".join(out) + "\n")


main()
ida_loader.set_database_flag(ida_loader.DBFL_KILL)
idc.qexit(0)
