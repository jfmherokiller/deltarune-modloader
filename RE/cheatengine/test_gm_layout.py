"""Offline checks for gm_layout.py against a synthetic process image (no game required)."""
import struct
import unittest

import gm_layout


class FakeMem:
    def __init__(self):
        self.blocks = {}

    def put(self, addr, data):
        self.blocks[addr] = bytearray(data)

    def raw(self, addr, n):
        for start, block in self.blocks.items():
            if start <= addr and addr + n <= start + len(block):
                return bytes(block[addr - start:addr - start + n])
        return None

    def u64(self, addr):
        b = self.raw(addr, 8)
        return struct.unpack("<Q", b)[0] if b else None

    def i32(self, addr):
        b = self.raw(addr, 4)
        return struct.unpack("<i", b)[0] if b else None

    def cstr(self, addr, maxlen):
        for start, block in self.blocks.items():
            if start <= addr < start + len(block):
                tail = bytes(block[addr - start:addr - start + maxlen + 1])
                z = tail.find(b"\0")
                return tail[:z].decode("latin1") if z >= 0 else None
        return None


DATA = 0x140600000
STRINGS = 0x20000000


def build(names_live, names_stale):
    """Two name tables in .data: a stale copy first, then the live one; neither has a count."""
    mem = FakeMem()
    strings, offsets = bytearray(), {}
    for n in (set(names_live) | set(names_stale)) - {None}:
        offsets[n] = STRINGS + len(strings)
        strings += n.encode() + b"\0"
    mem.put(STRINGS, strings)
    tables = []
    for i, names in enumerate((names_stale, names_live)):
        addr = 0x30000000 + i * 0x100000
        mem.put(addr, b"".join(struct.pack("<Q", offsets[n] if n else 0) for n in names))
        tables.append(addr)
    mem.put(DATA, struct.pack("<QQQ", 0, tables[0], tables[1]))
    layout = gm_layout.Layout(0x140000000, {".data": (DATA, mem.raw(DATA, 24)), ".rdata": (0, b"")})
    return mem, layout


class NameTable(unittest.TestCase):
    def test_finds_table_without_count_and_prefers_live_copy(self):
        live = [f"var_{i}" for i in range(64)]
        stale = live[:56] + [None] * 8         # load-time copy: names created later are missing
        mem, layout = build(live, stale)
        ids = [gm_layout.USER_VARIABLE_BASE + i for i in range(64)]
        self.assertEqual(gm_layout._find_name_table(mem, layout, ids), DATA + 16)
        self.assertEqual(gm_layout.name_from_table(mem, mem.u64(DATA + 16), ids[63]), "var_63")

    def test_member_names_with_dots_are_names(self):
        self.assertTrue(gm_layout.plausible_name("artifact.golden_pickaxe.name"))
        self.assertFalse(gm_layout.plausible_name("bad\x01name"))
        self.assertFalse(gm_layout.plausible_name(""))


class HashMap(unittest.TestCase):
    def test_map_header_and_slots(self):
        mem = FakeMem()
        obj, hashmap, elements = 0x1000, 0x2000, 0x3000
        mem.put(obj, b"\0" * 0x48 + struct.pack("<Q", hashmap))
        mem.put(hashmap, struct.pack("<iiiiQ", 4, 2, 3, 2, elements))
        mem.put(elements, struct.pack("<QiI", 0x5000, 100007, 9) + b"\0" * 16
                + struct.pack("<QiI", 0x5010, 100009, 3) + b"\0" * 16)
        self.assertIsNone(gm_layout.map_header(mem, obj, 0x08))
        self.assertEqual(gm_layout.variable_slots(mem, obj, 0x48), [(100007, 0x5000), (100009, 0x5010)])

    def test_rejects_non_power_of_two(self):
        mem = FakeMem()
        mem.put(0x1000, b"\0" * 0x48 + struct.pack("<Q", 0x2000))
        mem.put(0x2000, struct.pack("<iiiiQ", 6, 2, 5, 2, 0x3000))
        self.assertIsNone(gm_layout.map_header(mem, 0x1000, 0x48))


class Arrays(unittest.TestCase):
    def test_calibrates_elements_and_length(self):
        mem = FakeMem()
        arrays = []
        for k in range(3):
            arr, elems = 0x10000 + k * 0x1000, 0x20000 + k * 0x1000
            n = 3 + k
            mem.put(elems, b"".join(struct.pack("<dII", float(i + 1) * 10, 0, 0) for i in range(n)))
            block = bytearray(0xB0)
            struct.pack_into("<Q", block, 0x90, elems)
            struct.pack_into("<i", block, 0xA4, n)
            struct.pack_into("<i", block, 0xA8, 64)   # capacity: also decodes, but is larger
            mem.put(arr, block)
            arrays.append(arr)
        layout = gm_layout.Layout(0, {})
        gm_layout._calibrate_arrays(mem, layout, arrays)
        self.assertEqual(layout.array_layout, (0x90, 0xA4))


if __name__ == "__main__":
    unittest.main()
