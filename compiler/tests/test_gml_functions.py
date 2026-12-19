#!/usr/bin/env python3
"""Functions declared in runtime GML (ROADMAP 43): GmlObjectCompiler child records, gmlo::Linker.

    python3 -m unittest discover -s compiler/tests -v

compiler/fixtures/function_decls holds the snippets FunctionDeclProbe
(modloader/gml_runtime/tests/FunctionDeclProbe.cpp) compiled and ran in the game, under the names
the runtime gave them (src/gml_GlobalScript_gmlrt_<n>.gml, in compile order), the objects
GmlObjectCompiler makes of them against each game's data.win (objects_vm: the DELTARUNE launcher,
objects_yyc: Dwarf Eats Mountain), the bytes and child scripts the in-game linker produced
(linked_vm, linked_yyc: <label>.bin and <label>.txt) and the probe's logs.

The tests check the object format (GMLO 2 child records at instruction starts, constructor flags,
pushref operands), that the in-game linker changed only relocated operand words, that an offline
link with the ids it chose reproduces its bytes, that declared functions got consecutive new
script ids starting at the runner's script count, that a later object called the newest
declaration, and that every live check passed.
"""
import os, re, struct, sys, unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
import bytecode_fixup as fx  # noqa: E402
import gml_object as go  # noqa: E402

FIXTURE = os.path.join(HERE, "..", "fixtures", "function_decls")
PROBE = os.path.join(HERE, "..", "..", "modloader", "gml_runtime", "tests", "FunctionDeclProbe.cpp")
RUNNERS = {"vm": "vm_deltarune_launcher.log", "yyc": "yyc_dwarf_eats_mountain.log"}
# linked/<label> -> compile index (gml_GlobalScript_gmlrt_<n>); "caller again" is a relink of the
# cached "caller" object after rt_add was declared again.
LABELS = {"step_call": 0, "step_method_value": 1, "step_constructor": 2, "step_static": 3, "step_struct_method": 4,
          "declare": 5, "caller": 6, "caller_again": 6, "redeclare": 7, "throw": 8}
CONSTRUCTORS = ("gml_Script_RtA", "gml_Script_RtVec", "gml_Script____struct___")


def obj(kind, index):
    return go.load(os.path.join(FIXTURE, f"objects_{kind}", f"gml_GlobalScript_gmlrt_{index}.gmlo"))


def linked(kind, label):
    with open(os.path.join(FIXTURE, f"linked_{kind}", label + ".bin"), "rb") as f:
        data = f.read()
    children = []
    with open(os.path.join(FIXTURE, f"linked_{kind}", label + ".txt")) as f:
        for line in f:
            parts = line.split()
            if parts and parts[0] == "child":
                children.append((int(parts[1]), int(parts[2]), parts[3]))   # id, entry offset, name
    return data, children


def instr_words(word):
    size = (8, 4, 4, 8, 4, 4, 4, 4) + (0,) * 8
    return 1 + (size[(word >> 16) & 0xF] // 4 if word & 0x40000000 else 0)


def instruction_starts(code):
    starts, at = set(), 0
    while at < len(code):
        starts.add(at)
        at += 4 * instr_words(struct.unpack_from("<I", code, at)[0])
    return starts


def probe_sources():
    """The snippets as FunctionDeclProbe compiles them, in compile order."""
    with open(PROBE) as f:
        src = f.read()

    def lit(s):
        return "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', s)).encode().decode("unicode_escape")

    out = []
    for _label, decl, body, _want in re.findall(r'\{ "(step [^"]*)", ("(?:[^"\\]|\\.)*"), ("(?:[^"\\]|\\.)*"), "([^"]*)" \}', src):
        out.append(lit(decl) + "try {\n" + lit(body) + '\n} catch (_e) { return "ERR " + string(_e.message); }\n')
    for const in ("kDeclare", "kCaller", "kRedeclare", "kThrow"):
        m = re.search(r"constexpr const char\* %s =\s*((?:\s*\"(?:[^\"\\]|\\.)*\")+);" % const, src)
        out.append(lit(m.group(1)))
    return out


class FunctionObjectTest(unittest.TestCase):
    def test_fixture_sources_match_probe(self):
        sources = probe_sources()
        self.assertEqual(len(sources), 9)
        for i, text in enumerate(sources):
            with open(os.path.join(FIXTURE, "src", f"gml_GlobalScript_gmlrt_{i}.gml")) as f:
                self.assertEqual(f.read(), text, i)

    def test_children_at_instruction_starts(self):
        for kind in RUNNERS:
            for i in range(9):
                o = obj(kind, i)
                starts = instruction_starts(o.code)
                with self.subTest(kind=kind, index=i):
                    if i == 6:   # the caller declares nothing
                        self.assertFalse(o.children)
                    else:
                        self.assertTrue(o.children)
                    for c in o.children:
                        self.assertIn(c.offset, starts, c.name)
                        self.assertTrue(c.name.startswith("gml_Script_"), c.name)
                        self.assertEqual(c.constructor, c.name.startswith(CONSTRUCTORS), c.name)

    def test_every_child_is_referenced(self):
        # Each declared function is pushed as a value (push.i / pushref) for method(), or called.
        for kind in RUNNERS:
            for i in range(9):
                o = obj(kind, i)
                names = {r.name for r in o.relocs if r.kind == "func"}
                for c in o.children:
                    with self.subTest(kind=kind, index=i, child=c.name):
                        self.assertIn(c.name, names)

    def test_version_header(self):
        for kind in RUNNERS:
            for i in range(9):
                path = os.path.join(FIXTURE, f"objects_{kind}", f"gml_GlobalScript_gmlrt_{i}.gmlo")
                with open(path) as f:
                    header = f.readline().strip()
                self.assertEqual(header, "GMLO 2" if obj(kind, i).children else "GMLO 1", path)

    def test_pushref_operands(self):
        # 2024 codegen (YYC context) pushes function values with pushref, whose operand keeps the
        # script asset type (5) in its top byte; 2023 codegen (DELTARUNE) uses push.i.
        refs = {"vm": 0, "yyc": 0}
        for kind in RUNNERS:
            for i in range(9):
                o = obj(kind, i)
                for r in o.relocs:
                    first, operand = struct.unpack_from("<II", o.code, r.offset)
                    if r.kind == "func" and fx.is_pushref(first):
                        refs[kind] += 1
                        self.assertEqual(operand, 0x05000000, (kind, i, r))
        self.assertEqual(refs["vm"], 0)
        self.assertGreater(refs["yyc"], 0)


class FunctionLinkTest(unittest.TestCase):
    def test_only_relocated_words_change(self):
        for kind in RUNNERS:
            for label, index in LABELS.items():
                o = obj(kind, index)
                data, _ = linked(kind, label)
                self.assertEqual(len(o.code), len(data), (kind, label))   # nothing lowered: no game-script calls
                operands = {r.offset + 4 for r in o.relocs}
                for at in range(0, len(o.code), 4):
                    if at not in operands:
                        with self.subTest(kind=kind, label=label, offset=at):
                            self.assertEqual(o.code[at:at + 4], data[at:at + 4])

    def test_offline_link_reproduces_runtime_bytes(self):
        for kind in RUNNERS:
            for label, index in LABELS.items():
                o = obj(kind, index)
                data, _ = linked(kind, label)
                ids = go.runtime_ids(o, data)
                builtin_vars = {n: v for (k, n), v in ids.items() if k == "var" and v < fx.USER_ID_BASE}
                user_vars = {n: v - fx.USER_ID_BASE for (k, n), v in ids.items() if k == "var" and v >= fx.USER_ID_BASE}
                funcs = {n: v for (k, n), v in ids.items() if k == "func"}
                resolver = fx.Resolver(builtin_vars, funcs, user_vars)
                with self.subTest(kind=kind, label=label):
                    self.assertEqual(go.link(o, resolver, lambda s: ids[("string", s)]), data)

    def test_child_scripts(self):
        for kind, log in RUNNERS.items():
            with open(os.path.join(FIXTURE, "logs", log)) as f:
                before = int(re.search(r"script table: (\d+) scripts before", f.read()).group(1))
            next_id = fx.USER_ID_BASE + before
            for label, index in sorted(LABELS.items(), key=lambda kv: (kv[1], kv[0])):
                if label == "caller_again":
                    continue
                o = obj(kind, index)
                data, children = linked(kind, label)
                ids = go.runtime_ids(o, data)
                with self.subTest(kind=kind, label=label):
                    # one new script per child, consecutive, in link order, entered at its offset
                    self.assertEqual([c[2] for c in children], [c.name for c in o.children])
                    self.assertEqual([c[1] for c in children], [c.offset for c in o.children])
                    self.assertEqual([c[0] for c in children], list(range(next_id, next_id + len(children))))
                    for cid, _, name in children:
                        self.assertEqual(ids[("func", name)], cid)
                next_id += len(children)

    def test_calls_resolve_to_newest_declaration(self):
        for kind in RUNNERS:
            declare = dict((n, i) for i, _, n in linked(kind, "declare")[1])
            redeclare = dict((n, i) for i, _, n in linked(kind, "redeclare")[1])
            first = go.runtime_ids(obj(kind, 6), linked(kind, "caller")[0])
            again = go.runtime_ids(obj(kind, 6), linked(kind, "caller_again")[0])
            with self.subTest(kind=kind):
                self.assertEqual(first[("func", "gml_Script_rt_add")], declare["gml_Script_rt_add"])
                self.assertEqual(first[("func", "gml_Script_RtVec")], declare["gml_Script_RtVec"])
                self.assertEqual(again[("func", "gml_Script_rt_add")], redeclare["gml_Script_rt_add"])
                self.assertEqual(again[("func", "gml_Script_RtVec")], declare["gml_Script_RtVec"])

    def test_live_checks_passed(self):
        for kind, log in RUNNERS.items():
            with open(os.path.join(FIXTURE, "logs", log)) as f:
                text = f.read()
            with self.subTest(kind=kind):
                self.assertIn(f"{kind.upper()} runner", text)
                self.assertIn("probe done: 21 checks, 0 failure(s)", text)
                self.assertEqual(len(re.findall(r"check PASS", text)), len(re.findall(r"check ", text)))
                self.assertNotIn("FAIL", text)
                self.assertIn("calling game_end", text)


if __name__ == "__main__":
    unittest.main()
