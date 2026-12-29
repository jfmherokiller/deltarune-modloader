"""Find a GameMaker runner's structures in a running process, without fixed offsets.

Shared by the trainers in this folder. Everything is found from the runner itself, so a game
update or another GameMaker game does not break it:

* vtables of YYObjectBase / CInstance from the runner's MSVC RTTI;
* the global object: the YYObjectBase referenced from the runner's .data with the largest
  variable map (this also tells where YYObjectBase keeps that map: +0x48 on 2023.x runners,
  +0x08 on 2024.x);
* the variable name table: the char*[] referenced from .data whose entries name the most global
  variables (DELTARUNE's live table has no count next to it; 2024 runners keep load-time copies,
  which name fewer of the variables created at run time);
* the array layout (element pointer, length), checked by decoding real arrays;
* instances: a scan of writable memory for the CInstance vtable, with the CObjectGM* (object
  name) and {flags, id, object_index} offsets calibrated on the hits.

Supports the 64-bit Windows runner (also under Wine/Proton). `mem` is any object with
raw(addr, n) -> bytes|None, u64(addr), i32(addr) and cstr(addr, maxlen); the trainers' Mem class.
Same method as PINCE's libpince/gmcore.py (Tools -> Dissect GameMaker).

Run it to see which layout a running game uses (Linux, also Wine/Proton games):
    python3 RE/cheatengine/gm_layout.py <pid or exe name> [--instances]
"""
from __future__ import annotations

import re
import struct
from dataclasses import dataclass, field

USER_VARIABLE_BASE = 100000
KIND_REAL, KIND_STRING, KIND_ARRAY, KIND_PTR, KIND_UNDEFINED, KIND_OBJECT = 0, 1, 2, 3, 5, 6
KIND_INT32, KIND_INT64, KIND_NULL, KIND_BOOL, KIND_REF, KIND_UNSET = 7, 10, 12, 13, 15, 0xFFFFFF
VARMAP_OFFSETS = (0x48, 0x08)
CINSTANCE_OBJECT_OFFSETS = (0x90, 0x88, 0x98)
CINSTANCE_MEMBER_OFFSETS = (0xB0, 0xA8, 0xB8)
MEMBER_X_OFFSET = 0x38  # CInstance x/y floats, relative to the {flags, id, object_index} block
MAX_CAPACITY = 1 << 22
MAX_ARRAY_LENGTH = 1 << 20
_IDENTIFIER = re.compile(r"[A-Za-z_@][A-Za-z0-9_@]{0,255}")


class LayoutError(RuntimeError):
    pass


@dataclass
class Layout:
    base: int
    sections: dict = field(repr=False)          # name -> (address, bytes) for .rdata/.data
    vtable_object: int = 0
    vtable_instance: int = 0
    global_slots: list = field(default_factory=list)   # .data addresses holding the global object pointer
    varmap_offset: int = 0x48
    name_slot: int = 0                          # .data address holding the name table pointer, 0 if none
    array_layout: tuple | None = None           # (elements offset, length offset)
    object_offset: int | None = None            # CInstance -> CObjectGM*
    member_offset: int | None = None            # CInstance {flags, id, object_index}


def _sections(mem, base):
    pe = mem.i32(base + 0x3C)
    header = mem.raw(base + pe, 0x18) if pe else None
    if not header or header[:4] != b"PE\0\0":
        raise LayoutError("runner executable is not mapped")
    count, optional_size = struct.unpack_from("<H", header, 6)[0], struct.unpack_from("<H", header, 20)[0]
    if struct.unpack("<H", mem.raw(base + pe + 0x18, 2) or b"\0\0")[0] != 0x20B:
        raise LayoutError("32-bit runners (GameMaker Studio 1.4) are not supported")
    table = mem.raw(base + pe + 0x18 + optional_size, 40 * count) or b""
    out = {}
    for i in range(len(table) // 40):
        name = table[40 * i:40 * i + 8].rstrip(b"\0").decode("latin1")
        size, rva = struct.unpack_from("<II", table, 40 * i + 8)
        if name in (".rdata", ".data"):
            data = mem.raw(base + rva, size)
            if data is None:
                raise LayoutError(f"runner section {name} is not readable")
            out[name] = (base + rva, data)
    if len(out) != 2:
        raise LayoutError("runner executable has no .rdata/.data section")
    return out


def find_vtable(layout, class_name):
    """MSVC RTTI: type descriptor -> complete object locator -> vtable. 0 if absent."""
    base = layout.base
    mangled = f".?AV{class_name}@@\0".encode()
    descriptor = 0
    for name in (".data", ".rdata"):
        start, data = layout.sections[name]
        i = data.find(mangled)
        if i >= 0:
            descriptor = start + i - 0x10
            break
    if not descriptor:
        return 0
    rstart, rdata = layout.sections[".rdata"]
    needle = struct.pack("<I", descriptor - base)
    i = rdata.find(needle)
    while i >= 0:
        col = i - 12
        if col >= 0 and col % 4 == 0:
            sig, off, _, _, _, self_rva = struct.unpack_from("<IIIIII", rdata, col)
            if sig == 1 and off == 0 and self_rva == rstart + col - base:
                ref = rdata.find(struct.pack("<Q", rstart + col))
                while ref >= 0 and ref % 8:
                    ref = rdata.find(struct.pack("<Q", rstart + col), ref + 1)
                if ref >= 0:
                    return rstart + ref + 8
        i = rdata.find(needle, i + 1)
    return 0


def data_pointers(layout):
    """(slot address, value) of every aligned qword in .data that looks like a pointer."""
    start, data = layout.sections[".data"]
    values = struct.unpack_from(f"<{len(data) // 8}Q", data)
    return [(start + 8 * i, v) for i, v in enumerate(values) if v > 0x10000 and v & 7 == 0 and v >> 48 == 0]


def map_header(mem, obj, offset):
    """(capacity, elements) of the variable hash map at obj+offset, None if it isn't one.
    Header: {int capacity (power of 2), int count, int mask = capacity-1, int threshold, Element* elements}."""
    hashmap = mem.u64(obj + offset)
    header = mem.raw(hashmap, 24) if hashmap else None
    if header is None:
        return None
    capacity, count, mask = struct.unpack_from("<iii", header)
    if not 0 < capacity <= MAX_CAPACITY or capacity & (capacity - 1) or mask != capacity - 1 or not 0 <= count <= capacity:
        return None
    return capacity, struct.unpack_from("<Q", header, 16)[0]


def variable_slots(mem, obj, offset):
    """[(var id, RValue address)] of an object's variable map. Elements are {RValue*, int id, uint hash}."""
    header = map_header(mem, obj, offset)
    data = mem.raw(header[1], header[0] * 16) if header else None
    if data is None:
        return []
    out = []
    for i in range(header[0]):
        rvalue, key, hash_value = struct.unpack_from("<QiI", data, 16 * i)
        if hash_value and rvalue:
            out.append((key, rvalue))
    return out


def _find_global(mem, layout):
    best, best_count = [], 0
    for slot, value in data_pointers(layout):
        if mem.u64(value) != layout.vtable_object:
            continue
        for offset in VARMAP_OFFSETS:
            count = len(variable_slots(mem, value, offset))
            if count > best_count:
                best, best_count, layout.varmap_offset = [(slot, value)], count, offset
            elif count == best_count and count and offset == layout.varmap_offset:
                best.append((slot, value))
    if not best:
        raise LayoutError("global object not found")
    layout.global_slots = [slot for slot, _ in best]


def plausible_name(s):
    """A variable table entry: printable text (struct member names added at run time may be any text)."""
    return bool(s) and len(s) < 256 and s.isprintable() and "\ufffd" not in s


def name_from_table(mem, table, var_id):
    if not table or var_id < USER_VARIABLE_BASE:
        return None
    entry = mem.u64(table + 8 * (var_id - USER_VARIABLE_BASE))
    s = mem.cstr(entry, 255) if entry else None
    return s if plausible_name(s) else None


def _find_name_table(mem, layout, ids):
    """The char*[slot] table that names the most of the given variable ids; identifiers count double,
    so a pointer table of unrelated strings can't win. Needs no count next to the pointer."""
    ids = sorted(set(i for i in ids if i >= USER_VARIABLE_BASE))
    if len(ids) < 8:
        return 0
    probes = [ids[i * (len(ids) - 1) // 7] for i in range(8)]
    best, best_score = 0, len(ids) // 2
    for slot, table in data_pointers(layout):
        misses = 0
        for i in probes:
            if not name_from_table(mem, table, i):
                misses += 1
                if misses > 2:
                    break
        if misses > 2:
            continue
        score = 0
        for i in ids:
            s = name_from_table(mem, table, i)
            score += 2 if s and _IDENTIFIER.fullmatch(s) else 1 if s else 0
        if score > best_score:
            best, best_score = slot, score
    return best


def _plausible_rvalue(mem, raw):
    value, kind = struct.unpack_from("<Q", raw)[0], struct.unpack_from("<I", raw, 12)[0] & 0xFFFFFF
    if kind in (KIND_REAL, KIND_BOOL):
        number = struct.unpack_from("<d", raw)[0]
        if number == 0:
            return False
        return True if number == number and 1e-200 < abs(number) < 1e300 else None
    if kind in (KIND_INT32, KIND_INT64):
        return True
    if kind == KIND_STRING:
        return True if value and mem.cstr(mem.u64(value) or 0, 63) is not None else None
    if kind in (KIND_ARRAY, KIND_OBJECT):
        return True if value and mem.u64(value) is not None else None
    if kind in (KIND_UNDEFINED, KIND_UNSET, KIND_NULL, KIND_PTR, KIND_REF):
        return False
    return None


def array_fields(mem, array, layout_pair):
    """(elements, length, set elements among the first 16), None if the layout doesn't fit this array."""
    elements, length = mem.u64(array + layout_pair[0]), mem.i32(array + layout_pair[1])
    if length is None or not 0 <= length <= MAX_ARRAY_LENGTH or (length and not elements):
        return None
    sample = min(length, 16)
    data = mem.raw(elements, 16 * sample) if sample else b""
    if data is None:
        return None
    set_count = 0
    for i in range(sample):
        plausible = _plausible_rvalue(mem, data[16 * i:16 * i + 16])
        if plausible is None:
            return None
        set_count += plausible
    return elements, length, set_count


def _calibrate_arrays(mem, layout, arrays):
    """The (elements, length) offsets that decode every sampled array into the most set RValues;
    of equally good length fields (length vs capacity) the smaller is the length."""
    arrays = arrays[:64]
    best, best_score = None, None
    for eo in range(0, 0xB0, 8):
        for lo in range(0, 0xB0, 4):
            if lo // 8 == eo // 8:
                continue
            fields = [array_fields(mem, a, (eo, lo)) for a in arrays]
            if None in fields:
                continue
            score = (sum(f[2] for f in fields), -sum(f[1] for f in fields))
            if score[0] and (best_score is None or score > best_score):
                best, best_score = (eo, lo), score
    layout.array_layout = best


def discover(mem, base):
    """Find everything listed in the module docstring. Raises LayoutError."""
    layout = Layout(base, _sections(mem, base))
    layout.vtable_object = find_vtable(layout, "YYObjectBase")
    layout.vtable_instance = find_vtable(layout, "CInstance")
    if not layout.vtable_object or not layout.vtable_instance:
        raise LayoutError("not a GameMaker runner (no YYObjectBase/CInstance RTTI)")
    _find_global(mem, layout)
    slots = variable_slots(mem, global_object(mem, layout), layout.varmap_offset)
    layout.name_slot = _find_name_table(mem, layout, [key for key, _ in slots])
    arrays = []
    for _, rvalue in slots:
        raw = mem.raw(rvalue, 16)
        if raw and struct.unpack_from("<I", raw, 12)[0] & 0xFFFFFF == KIND_ARRAY:
            arrays.append(struct.unpack_from("<Q", raw)[0])
    _calibrate_arrays(mem, layout, arrays)
    return layout


def global_object(mem, layout):
    """The current global object (re-read every call: game_restart replaces it), 0 if none."""
    for slot in layout.global_slots:
        value = mem.u64(slot)
        if value and mem.u64(value) == layout.vtable_object and map_header(mem, value, layout.varmap_offset):
            return value
    return 0


def name_table(mem, layout):
    return mem.u64(layout.name_slot) if layout.name_slot else 0


# ---------------------------------------------------------------- instances
def calibrate_instances(mem, layout, candidates):
    object_votes = dict.fromkeys(CINSTANCE_OBJECT_OFFSETS, 0)
    member_votes = dict.fromkeys(CINSTANCE_MEMBER_OFFSETS, 0)
    for address in candidates[:256]:
        for offset in CINSTANCE_OBJECT_OFFSETS:
            name = mem.cstr(mem.u64(mem.u64(address + offset) or 0) or 0, 127)
            object_votes[offset] += bool(name and _IDENTIFIER.fullmatch(name))
        for offset in CINSTANCE_MEMBER_OFFSETS:
            iid, index = mem.i32(address + offset + 4), mem.i32(address + offset + 8)
            member_votes[offset] += iid is not None and iid >= USER_VARIABLE_BASE and index is not None and 0 <= index < 1 << 20
    offset, votes = max(object_votes.items(), key=lambda kv: kv[1])
    layout.object_offset = offset if votes else None
    offset, votes = max(member_votes.items(), key=lambda kv: kv[1])
    layout.member_offset = offset if votes else None


def scan_qword(pid, value, mem):
    """Every 8-aligned address in the process' private writable memory holding value."""
    needle = struct.pack("<Q", value)
    hits = []
    with open(f"/proc/{pid}/maps") as maps:
        for line in maps:
            parts = line.split(None, 5)
            if not parts[1].startswith("rw") or (len(parts) > 5 and parts[5].strip().startswith("/")):
                continue
            start, end = (int(x, 16) for x in parts[0].split("-"))
            for chunk in range(start, end, 64 << 20):
                size = min(64 << 20, end - chunk)
                data = mem.raw(chunk, size)
                if data is None:
                    continue
                i = data.find(needle)
                while i >= 0:
                    if i % 8 == 0:
                        hits.append(chunk + i)
                    i = data.find(needle, i + 1)
    return hits


def instance_info(mem, layout, address):
    """(object name, id, object_index, x, y) of a constructed CInstance, None otherwise."""
    if layout.object_offset is None or mem.u64(address) != layout.vtable_instance:
        return None
    object_gm = mem.u64(address + layout.object_offset)
    name = mem.cstr(mem.u64(object_gm) or 0, 127) if object_gm else None
    if not name or not _IDENTIFIER.fullmatch(name):
        return None
    if layout.member_offset is None:
        return name, 0, -1, None, None
    members = mem.raw(address + layout.member_offset, MEMBER_X_OFFSET + 8)
    if members is None:
        return name, 0, -1, None, None
    _, iid, index = struct.unpack_from("<Iii", members)
    x, y = struct.unpack_from("<ff", members, MEMBER_X_OFFSET)
    return name, iid, index, x, y


def instances(mem, layout, pid):
    """[(address, object name, id, object_index, x, y)] of live instances, sorted by object name and id."""
    candidates = scan_qword(pid, layout.vtable_instance, mem)
    if layout.object_offset is None:
        calibrate_instances(mem, layout, candidates)
    out = []
    for address in candidates:
        info = instance_info(mem, layout, address)
        if info:
            out.append((address, *info))
    return sorted(out, key=lambda row: (row[1].lower(), row[2]))


# ---------------------------------------------------------------- command line
class ProcMem:
    """Read-only /proc/<pid>/mem access with the interface discover() expects."""

    def __init__(self, pid):
        self.pid = pid
        self.fd = open(f"/proc/{pid}/mem", "rb", buffering=0)

    def raw(self, addr, n):
        try:
            self.fd.seek(addr)
            data = self.fd.read(n)
        except (OSError, OverflowError, ValueError):
            return None
        return data if data and len(data) == n else None

    def u64(self, addr):
        b = self.raw(addr, 8) if addr else None
        return struct.unpack("<Q", b)[0] if b else None

    def i32(self, addr):
        b = self.raw(addr, 4) if addr else None
        return struct.unpack("<i", b)[0] if b else None

    def cstr(self, addr, maxlen):
        b = (self.raw(addr, maxlen + 1) or self.raw(addr, 16)) if addr else None
        if not b or b"\0" not in b:
            return None
        return b[:b.index(b"\0")].decode("utf-8", "replace")


def runner_module(pid):
    """(base, path) of the process' main runner exe: the lowest-mapped .exe."""
    best = None
    with open(f"/proc/{pid}/maps") as maps:
        for line in maps:
            parts = line.split(None, 5)
            path = parts[5].strip() if len(parts) > 5 else ""
            if path.lower().endswith(".exe") and int(parts[2], 16) == 0:
                base = int(parts[0].split("-")[0], 16)
                if best is None or base < best[0]:
                    best = (base, path)
    return best


def find_process(arg):
    if arg.isdigit():
        return int(arg)
    import os
    for pid in sorted((int(p) for p in os.listdir("/proc") if p.isdigit()), reverse=True):
        try:
            cmd = open(f"/proc/{pid}/cmdline", "rb").read().replace(b"\0", b" ").decode("utf-8", "replace")
        except OSError:
            continue
        if arg.lower() in cmd.lower() and ".exe" in cmd.lower() and runner_module(pid):
            return pid
    raise SystemExit(f"no running process matches {arg!r}")


def main(argv):
    if not argv:
        raise SystemExit(__doc__)
    pid = find_process(argv[0])
    module = runner_module(pid)
    if not module:
        raise SystemExit(f"pid {pid}: no .exe mapped")
    mem = ProcMem(pid)
    layout = discover(mem, module[0])
    g = global_object(mem, layout)
    count = len(variable_slots(mem, g, layout.varmap_offset))
    table = name_table(mem, layout)
    named = sum(1 for key, _ in variable_slots(mem, g, layout.varmap_offset) if name_from_table(mem, table, key))
    print(f"pid {pid}  {module[1]} @ {module[0]:#x}")
    print(f"  vtables          YYObjectBase {layout.vtable_object:#x}, CInstance {layout.vtable_instance:#x}")
    print(f"  global object    {g:#x} (pointer at {layout.global_slots[0]:#x}), {count} variables, {named} named")
    print(f"  variable map     YYObjectBase+{layout.varmap_offset:#x}")
    print(f"  name table       {table:#x} (pointer at {layout.name_slot:#x})" if table else "  name table       not found")
    if layout.array_layout:
        print(f"  arrays           elements +{layout.array_layout[0]:#x}, length +{layout.array_layout[1]:#x}")
    else:
        print("  arrays           not calibrated (no global arrays)")
    rows = instances(mem, layout, pid)
    print(f"  CInstance        object +{layout.object_offset:#x}, id/object_index block +{layout.member_offset:#x}"
          if layout.object_offset is not None and layout.member_offset is not None else "  CInstance        offsets not calibrated")
    print(f"  instances        {len(rows)}")
    if "--instances" in argv:
        for address, name, iid, index, x, y in rows:
            position = f"x={x:.1f} y={y:.1f}" if x is not None else ""
            print(f"    {address:#x}  {name:<32} id={iid:<8} object_index={index:<5} {position}")


if __name__ == "__main__":
    import sys
    main(sys.argv[1:])
