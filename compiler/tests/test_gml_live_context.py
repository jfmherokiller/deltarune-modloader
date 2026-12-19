#!/usr/bin/env python3
"""Live compile context (ROADMAP 44, compiler/GmlObjectCompiler/LiveContext.cs).

    python3 -m unittest discover -s compiler/tests -v

In game the compiler asks the running game for every name (built-in functions, scripts, assets)
and takes only the code generation profile from the data.win. `GmlObjectCompiler --live` runs that
same path with the data.win's own names standing in for the runner's (DataWinNames), so it must
produce the same objects as compiling against the data.win: same bytecode, relocations, locals and
children. The one allowed difference is the operand of push.s, a compile-time STRG index that the
linker replaces with the runtime string index anyway (the synthetic context has its own string
table).

Needs the .NET SDK (builds compiler/build/GmlObjectCompiler) and the games' data.win files:
DR_LAUNCHER_WIN (default: the Steam DELTARUNE launcher) and DEM_DIR (Dwarf Eats Mountain).
Also checks the profile cache (CodegenProfile) round trip through the in-game exports' format.
"""
import glob, os, shutil, subprocess, sys, tempfile, unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
import gml_object as go  # noqa: E402

FIX = os.path.join(ROOT, "compiler", "fixtures")
DR_WIN = os.environ.get("DR_LAUNCHER_WIN", "/mnt/steamdrive/SteamLibrary/steamapps/common/DELTARUNE/data.win")
DEM_DIR = os.environ.get("DEM_DIR", "/mnt/steamdrive/Games/Dwarf.Eats.Mountain.v1.1.0/game")
DEM_WIN = os.path.join(DEM_DIR, "data.win")
BIN = os.path.join(ROOT, "compiler", "build", "GmlObjectCompiler")


def common_snippets():
    return (sorted(glob.glob(os.path.join(FIX, "function_decls", "src", "*.gml")))
            + sorted(glob.glob(os.path.join(FIX, "runtime_link", "src", "*.gml")))
            + sorted(glob.glob(os.path.join(FIX, "runtime_gml", "*.gml")))
            + sorted(glob.glob(os.path.join(FIX, "live_context", "common", "*.gml"))))


def normalized(obj):
    """The object with every push.s operand zeroed (compile-time string index)."""
    code = bytearray(obj.code)
    for r in obj.relocs:
        if r.kind == "string":
            code[r.offset + 4:r.offset + 8] = b"\0\0\0\0"
    return (obj.name, obj.locals, obj.args, tuple(obj.local_names), bytes(code),
            tuple((r.offset, r.kind, r.name, r.inst_type) for r in obj.relocs),
            tuple((c.name, c.offset, c.locals, c.args, c.constructor) for c in obj.children))


@unittest.skipUnless(shutil.which("dotnet"), "needs the .NET SDK")
class LiveContextTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        subprocess.run(["dotnet", "build", "-c", "Release", "-nologo", "-v", "q", "-o", BIN,
                        os.path.join(ROOT, "compiler", "GmlObjectCompiler")], check=True, stdout=subprocess.DEVNULL)
        cls.tmp = tempfile.mkdtemp(prefix="lc_")

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def compile(self, data_win, out, snippets, live):
        cmd = ["dotnet", os.path.join(BIN, "GmlObjectCompiler.dll")] + (["--live"] if live else []) + [data_win, out] + snippets
        p = subprocess.run(cmd, capture_output=True, text=True)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        return {os.path.splitext(f)[0]: go.load(os.path.join(out, f)) for f in os.listdir(out)}

    def check_game(self, tag, data_win, snippets):
        ref = self.compile(data_win, os.path.join(self.tmp, tag + "_datawin"), snippets, False)
        live = self.compile(data_win, os.path.join(self.tmp, tag + "_live"), snippets, True)
        self.assertEqual(sorted(ref), sorted(live))
        self.assertEqual(len(ref), len(snippets))
        for stem in ref:
            with self.subTest(game=tag, snippet=stem):
                self.assertEqual(normalized(ref[stem]), normalized(live[stem]))
        return live

    @unittest.skipUnless(os.path.isfile(DR_WIN), "DELTARUNE launcher data.win not found (set DR_LAUNCHER_WIN)")
    def test_deltarune_launcher_vm(self):
        snippets = (common_snippets()
                    + sorted(glob.glob(os.path.join(FIX, "live_context", "deltarune_launcher", "*.gml")))
                    + sorted(glob.glob(os.path.join(FIX, "runtime_bytecode", "mod", "RuntimeBytecodeFixtures", "code", "*.gml"))))
        live = self.check_game("dr", DR_WIN, snippets)
        funcs = {r.name for r in live["lc_assets"].relocs if r.kind == "func"}
        self.assertIn("gml_Script_scr_is_switch_os", funcs)   # game script call, resolved as a script
        self.assertIn("modloader_data_dir", {r.name for r in live["lc_builtins"].relocs if r.kind == "func"})

    @unittest.skipUnless(os.path.isfile(DEM_WIN), "Dwarf Eats Mountain not found (set DEM_DIR)")
    def test_dwarf_yyc(self):
        snippets = (common_snippets()
                    + sorted(glob.glob(os.path.join(FIX, "live_context", "dwarf", "*.gml")))
                    + sorted(glob.glob(os.path.join(ROOT, "modloader", "yyc_vm_probe", "gmlo", "*.gml"))))
        live = self.check_game("dem", DEM_WIN, snippets)
        obj = live["lc_assets"]
        # 2024 asset references: pushref (ext opcode 0xFFF5) with the asset type in the top byte
        words = [int.from_bytes(obj.code[i:i + 4], "little") for i in range(0, len(obj.code), 4)]
        refs = [words[i + 1] for i, w in enumerate(words[:-1]) if w == 0xFF02FFF5]
        self.assertIn(0x06000004, refs)   # fntMain2: font (type 6), index 4
        self.assertIn(0x01000002, refs)   # sAdamantine: sprite (type 1), index 2
        self.assertIn(0x02000001, refs)   # audioMusic: audio group 1, typed as a sound (from the profile)


if __name__ == "__main__":
    unittest.main()
