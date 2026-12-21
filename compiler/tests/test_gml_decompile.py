#!/usr/bin/env python3
"""Live VM decompilation (ROADMAP 68, compiler/GmlObjectCompiler/ObjectDecompiler.cs).

    python3 -m unittest discover -s compiler/tests -v

In game, RunnerEditor unlinks the bytecode the VM holds for a script or event into a linkable
object (modloader/include/gmlo_unlink.hpp) and the in-process compiler decompiles it. Here the
same managed path runs offline on SYNTHETIC fixtures only (compiler/fixtures/live_decompile: a
code generation profile, a names file standing in for the runner, and the repository's own GML
snippets; no game code or data.win):

- every snippet compiles, decompiles, and the decompiled GML compiles back to the same object
  (bytecode, relocations, children; push.s operands are compile-time string indices and are
  compared by their relocation text instead);
- asset ids used as values come back as the runner's asset names;
- malformed objects (truncated bytecode, relocations that are not on an instruction or that name
  the wrong kind of operand, operands left unnamed) are refused with an error, never decompiled.
"""
import glob, os, shutil, subprocess, sys, tempfile, unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
import gml_object as go  # noqa: E402

FIX = os.path.join(ROOT, "compiler", "fixtures", "live_decompile")
PROFILE = os.path.join(FIX, "profile_vm2023.txt")
NAMES = os.path.join(FIX, "names.txt")
BIN = os.path.join(ROOT, "compiler", "build", "GmlObjectCompiler")
EXE = os.path.join(BIN, "GmlObjectCompiler")


def normalized(obj):
    code = bytearray(obj.code)
    for r in obj.relocs:
        if r.kind == "string":
            code[r.offset + 4:r.offset + 8] = b"\0\0\0\0"
    return (obj.name, obj.locals, obj.args, bytes(code),
            tuple((r.offset, r.kind, r.name, r.inst_type) for r in obj.relocs),
            tuple((c.name, c.offset, c.locals, c.args, c.constructor) for c in obj.children))


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def write(path, text):
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def run(*args):
    return subprocess.run([EXE, "--profile", PROFILE, "--names", NAMES, *args], capture_output=True, text=True)


@unittest.skipUnless(shutil.which("dotnet"), "needs the .NET SDK")
class DecompileTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        subprocess.run(["dotnet", "build", "-c", "Release", "-nologo", "-v", "q", "-o", BIN,
                        os.path.join(ROOT, "compiler", "GmlObjectCompiler")], check=True, stdout=subprocess.DEVNULL)
        cls.tmp = tempfile.mkdtemp(prefix="dec_")
        cls.sources = sorted(glob.glob(os.path.join(FIX, "src", "*.gml")))
        objs = os.path.join(cls.tmp, "obj")
        r = run(objs, *cls.sources)
        assert r.returncode == 0, r.stderr
        cls.objects = sorted(glob.glob(os.path.join(objs, "*.gmlo")))
        gml = os.path.join(cls.tmp, "gml")
        r = run("--decompile", gml, *cls.objects)
        assert r.returncode == 0, r.stderr
        cls.decompiled = {os.path.basename(p): read(p) for p in glob.glob(os.path.join(gml, "*.gml"))}

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def test_every_fixture_decompiles(self):
        self.assertGreaterEqual(len(self.sources), 5)
        self.assertEqual(len(self.decompiled), len(self.sources))

    def test_recompiles_to_the_same_object(self):
        again_src = os.path.join(self.tmp, "again_src")
        os.makedirs(again_src, exist_ok=True)
        for name, text in self.decompiled.items():
            write(os.path.join(again_src, name), text)
        again = os.path.join(self.tmp, "again")
        r = run(again, *sorted(glob.glob(os.path.join(again_src, "*.gml"))))
        self.assertEqual(r.returncode, 0, r.stderr)
        for path in self.objects:
            with self.subTest(os.path.basename(path)):
                a = go.parse(read(path))
                b = go.parse(read(os.path.join(again, os.path.basename(path))))
                self.assertEqual(normalized(a), normalized(b))

    def test_native_unlink_output_decompiles_the_same(self):
        """The objects gmlo_unlink.hpp writes (here from a fake runner) are what the managed
        decompiler reads, and give the same GML as the compiler's own objects."""
        gxx = shutil.which("g++")
        if not gxx:
            self.skipTest("needs g++")
        exe = os.path.join(self.tmp, "unlink-test")
        subprocess.run([gxx, "-std=c++20", "-O1", "-I", os.path.join(ROOT, "modloader", "include"),
                        os.path.join(ROOT, "modloader", "gml_runtime", "tests", "unlink_test.cpp"), "-o", exe], check=True)
        unlinked = os.path.join(self.tmp, "unlinked")
        os.makedirs(unlinked, exist_ok=True)
        r = subprocess.run([exe, "--unlink", os.path.join(self.tmp, "obj"), unlinked], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        out = os.path.join(self.tmp, "unlinked_gml")
        r = run("--decompile", out, *sorted(glob.glob(os.path.join(unlinked, "*.gmlo"))))
        self.assertEqual(r.returncode, 0, r.stderr)
        for name, text in self.decompiled.items():
            with self.subTest(name):
                self.assertEqual(read(os.path.join(out, name)), text)

    def test_names_come_from_the_runner(self):
        create = self.decompiled["gml_Object_obj_fixture_marker_Create_0.gml"]
        for name in ("obj_fixture_player", "spr_fixture_icon", "snd_fixture_beep", "new FixtureCtor(21)", "scr_fixture_log"):
            self.assertIn(name, create)
        step = self.decompiled["gml_Object_obj_fixture_player_Step_0.gml"]
        self.assertIn("global.fixture_steps += 1", step)
        self.assertIn("scr_fixture_add(i, 2)", step)
        script = self.decompiled["gml_GlobalScript_scr_fixture_add.gml"]
        self.assertIn("function scr_fixture_add(", script)
        self.assertIn("function scr_fixture_log(", script)
        self.assertIn("with (obj_fixture_marker)", script)
        draw = self.decompiled["gml_Object_obj_fixture_player_Draw_64.gml"]
        self.assertIn(r'"quote \" backslash \\ tab\tnewline\nend"', draw)

    def malformed(self, mutate, expect):
        source = read(os.path.join(self.tmp, "obj", "gml_Object_obj_fixture_player_Step_0.gmlo"))
        text = mutate(source, go.parse(source))
        path = os.path.join(self.tmp, "bad.gmlo")
        write(path, text)
        r = run("--decompile", os.path.join(self.tmp, "bad"), path)
        self.assertNotEqual(r.returncode, 0, r.stdout)
        self.assertRegex(r.stderr, expect)
        self.assertFalse(os.path.exists(os.path.join(self.tmp, "bad", "bad.gml")))

    def test_truncated_bytecode_is_refused(self):
        def cut(text, obj):
            words = [l for l in text.split("\n") if l.startswith("code ")][0]
            # drop the last two words and every relocation that pointed into them
            kept = words.split(" ")[:-2]
            limit = (len(kept) - 1) * 4
            lines = [(" ".join(kept) if l == words else l) for l in text.split("\n")
                     if not (l.startswith("reloc ") and int(l.split(" ")[1]) + 8 > limit)]
            return "\n".join(lines)
        self.malformed(cut, r"InvalidDataException")

    def test_relocation_off_an_instruction_is_refused(self):
        obj_reloc = lambda text, obj: text.replace(f"reloc {obj.relocs[0].offset} ", f"reloc {obj.relocs[0].offset + 4} ", 1)
        self.malformed(obj_reloc, r"(not on an instruction|outside the code|relocation)")

    def test_wrong_operand_kind_is_refused(self):
        def swap(text, obj):
            call = next(r for r in obj.relocs if r.kind == "func")
            return text.replace(f"reloc {call.offset} func {call.name}", f"reloc {call.offset} var -1 {call.name}", 1)
        self.malformed(swap, r"variable relocation at byte \d+ on Call")

    def test_unnamed_operand_is_refused(self):
        def drop(text, obj):
            var = next(r for r in obj.relocs if r.kind == "var")
            return "\n".join(l for l in text.split("\n") if not l.startswith(f"reloc {var.offset} var "))
        self.malformed(drop, r"unnamed variable operand")

    def test_missing_end_is_refused(self):
        self.malformed(lambda text, obj: text.replace("\nend\n", "\n"), r"missing end")


if __name__ == "__main__":
    unittest.main()
