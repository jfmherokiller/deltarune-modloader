"""IDAPython: name GameMaker's built-in function table (`the_functions`) and its helpers.

Usage (headless, on a COPY of the database; the script saves and exits):

    idat -A -S"tools/ida_name_function_table.py [key=0xEA ...]" -Llog.txt copy.i64

Keys (defaults are DELTARUNE, runner 2023.x, see RE/04_builtin_functions.md):

    the_functions=0x1408C9E40   RFunction* array (heap, grown by Function_Add)
    the_numb=0x1408C9E48        int count
    the_functions_capacity=0x1408C9E4C   int capacity (grows by 500)
    Code_Function_Find=0x1401BA8B0       bool(const char* name, int* id)
    Function_GetInfo=0x1401BA990         (id, &name, &func, &argc)
    Function_DeleteAll=0x1401BA9E0       frees the array, zeroes count/capacity
    Function_ReplaceByName=0x1401BAB30   (name, func): overwrite func of a named entry
    key=0  skips that name (e.g. on a runner where the helper is inlined)

Dwarf Eats Mountain (2024.14 runner): the_functions=0x141E8AC80, Code_Function_Find=0x14100BA20,
other keys unverified there - pass =0 for them.

Creates local type `RFunction` (YYToolkit's RFunctionStringRef: name, routine, argc,
usage count; 24 bytes) and types the globals. Function names are only applied where the
address still carries an auto name (sub_/unk_/qword_/dword_), so manual names are kept.
Prints one line per action; exit code 0.
"""
import idc
import ida_name
import ida_typeinf
import ida_loader
import ida_auto

DEFAULTS = {
    "the_functions": 0x1408C9E40,
    "the_numb": 0x1408C9E48,
    "the_functions_capacity": 0x1408C9E4C,
    "Code_Function_Find": 0x1401BA8B0,
    "Function_GetInfo": 0x1401BA990,
    "Function_DeleteAll": 0x1401BA9E0,
    "Function_ReplaceByName": 0x1401BAB30,
}

DECLS = """
struct RValue;
typedef struct RValue RValue;
typedef void (__fastcall *TRoutine)(RValue *result, void *self, void *other, int argc, RValue *args);
struct RFunction
{
  const char *m_Name;
  TRoutine m_Routine;
  int m_ArgumentCount;
  int m_UsageCount;
};
"""

TYPES = {
    "the_functions": "RFunction *the_functions;",
    "the_numb": "int the_numb;",
    "the_functions_capacity": "int the_functions_capacity;",
    "Code_Function_Find": "bool __fastcall Code_Function_Find(const char *name, int *id);",
    "Function_GetInfo": "void __fastcall Function_GetInfo(int id, const char **name, TRoutine *func, int *argc);",
    "Function_DeleteAll": "__int64 Function_DeleteAll();",
    "Function_ReplaceByName": "void __fastcall Function_ReplaceByName(const char *name, TRoutine func);",
}

COMMENTS = {
    "the_functions": "RFunction[the_numb]: built-in function table filled by Function_Add; "
                     "builtin id = index (ids < 100000). DoCall/script_execute call [id].m_Routine.",
}

AUTO_PREFIXES = ("sub_", "unk_", "qword_", "dword_", "byte_", "off_")


def parse_args():
    addrs = dict(DEFAULTS)
    for arg in idc.ARGV[1:]:
        if arg.startswith("--"):
            continue
        key, _, val = arg.partition("=")
        if key not in addrs:
            raise SystemExit("unknown key %s" % key)
        addrs[key] = int(val, 0)
    return addrs


def main():
    ida_auto.auto_wait()
    til = ida_typeinf.get_idati()
    decls = DECLS
    if ida_typeinf.tinfo_t().get_named_type(til, "RValue"):
        # keep the IDB's own RValue definition
        decls = decls.replace("struct RValue;\ntypedef struct RValue RValue;\n", "")
    if ida_typeinf.idc_parse_types(decls, 0) != 0:
        print("[ft] type parse reported errors")
    for name, ea in parse_args().items():
        if not ea:
            print("[ft] skip %s" % name)
            continue
        cur = ida_name.get_name(ea)
        if cur != name and cur and not cur.startswith(AUTO_PREFIXES):
            print("[ft] keep manual name %s at %#x (wanted %s)" % (cur, ea, name))
        elif cur != name:
            ok = ida_name.set_name(ea, name, ida_name.SN_NOWARN | ida_name.SN_NOCHECK)
            print("[ft] %s %#x %s -> %s" % ("rename" if ok else "FAILED", ea, cur, name))
        decl = TYPES.get(name)
        if decl:
            ok = idc.SetType(ea, decl)
            print("[ft] type %s: %s" % (name, "ok" if ok else "FAILED"))
        if name in COMMENTS:
            idc.set_cmt(ea, COMMENTS[name], 0)
        print("[ft] %s type now: %s" % (name, idc.get_type(ea)))
    # Older notes in the IDB spell the table by its auto name; rewrite them.
    fa = ida_name.get_name_ea(idc.BADADDR, "Function_Add")
    if fa != idc.BADADDR:
        for rpt in (0, 1):
            c = idc.get_func_cmt(fa, rpt)
            if c and "qword_1408C9E40" in c:
                idc.set_func_cmt(fa, c.replace("qword_1408C9E40", "the_functions"), rpt)
                print("[ft] Function_Add comment updated")
    try:
        import ida_hexrays
        if ida_hexrays.init_hexrays_plugin():
            ida_hexrays.clear_cached_cfuncs()
    except Exception as e:  # decompiler absent: names still apply
        print("[ft] no decompiler cache clear: %s" % e)
    del til


main()
if "--nosave" not in idc.ARGV:
    ida_loader.save_database(None, 0)
else:
    ida_loader.set_database_flag(ida_loader.DBFL_KILL)
idc.qexit(0)
