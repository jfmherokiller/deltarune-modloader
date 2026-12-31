#!/usr/bin/env python3
"""One broken mod must not take the others down (modloader/tools/ImportLooseMod.csx).

    python3 -m unittest compiler.tests.test_loose_isolation -v      (from the repo root)

Runs the native Linux LooseModCompiler (`compiler/build.sh linux-x64`) on chapter 2's vanilla
data.win with throwaway mods and looks for each mod's marker strings in the result:
- a mod with a full .gml that does not compile is left out as a whole, the other mods are built in,
  and an earlier mod's version of an entry the broken mod also replaces is used again;
- an unreadable sprite PNG skips that sprite only;
- when every mod is broken the compiler fails and sends nothing (the loader then runs vanilla).
Skipped when the game (env DELTARUNE_DIR) or the compiler build is missing.
"""
import os, shutil, struct, subprocess, tempfile, unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
COMPILER = os.path.join(REPO, "compiler", "build", "linux-x64", "LooseModCompiler")
SCRIPT = os.path.join(REPO, "modloader", "tools", "ImportLooseMod.csx")
GAME = os.environ.get("DELTARUNE_DIR", "/mnt/steamdrive/SteamLibrary/steamapps/common/DELTARUNE")
DATA_WIN = os.path.join(GAME, "chapter2_windows", "data.win")


def script(name, marker):
    return f'function {name}()\n{{\n    return "{marker}";\n}}\n'


@unittest.skipUnless(os.path.isfile(DATA_WIN), "DELTARUNE not found (set DELTARUNE_DIR)")
@unittest.skipUnless(os.path.isfile(COMPILER), "run compiler/build.sh linux-x64 first")
class LooseIsolationTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="loose_isolation_")
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)
        self.roots = []

    def mod(self, name, files):
        root = os.path.join(self.tmp, "mods", name, "chapter2_windows")
        for rel, content in files.items():
            path = os.path.join(root, rel)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "wb") as f:
                f.write(content.encode() if isinstance(content, str) else content)
        self.roots.append(root)

    def compile(self):
        out = os.path.join(self.tmp, "out.bin")
        open(out, "wb").close()
        env = dict(os.environ, DR_MOD_DIRS=";".join(self.roots), DR_OUT_PIPE=out)
        p = subprocess.run([COMPILER, "load", DATA_WIN, "-s", SCRIPT], env=env, capture_output=True, text=True, timeout=600)
        with open(out, "rb") as f:
            blob = f.read()
        data = blob[8:8 + struct.unpack_from("<q", blob, 0)[0]] if len(blob) > 8 else b""
        return p.returncode, p.stdout + p.stderr, data

    def test_broken_mod_is_left_out_whole(self):
        shared = "code/gml_GlobalScript_scr_iso_shared.gml"
        self.mod("AGood", {shared: script("scr_iso_shared", "iso_marker_shared_good"),
                           "code/gml_GlobalScript_scr_iso_good.gml": script("scr_iso_good", "iso_marker_good")})
        self.mod("BBroken", {shared: script("scr_iso_shared", "iso_marker_shared_broken"),
                             "code/gml_GlobalScript_scr_iso_fine.gml": script("scr_iso_fine", "iso_marker_fine"),
                             "code/gml_GlobalScript_scr_iso_bad.gml": "function scr_iso_bad( {\n"})
        code, log, data = self.compile()
        self.assertEqual(code, 0, log)
        self.assertIn("mod(s) skipped for this data.win: BBroken;", log)
        self.assertIn("gml_GlobalScript_scr_iso_bad.gml does not compile", log)
        self.assertIn(b"iso_marker_good", data)
        self.assertIn(b"iso_marker_shared_good", data)
        self.assertNotIn(b"iso_marker_shared_broken", data)
        self.assertNotIn(b"iso_marker_fine", data)

    def test_bad_png_skips_only_the_sprite(self):
        self.mod("AGood", {"code/gml_GlobalScript_scr_iso_good.gml": script("scr_iso_good", "iso_marker_good")})
        self.mod("BPng", {"sprites/spr_iso_bad_0.png": b"not a png",
                          "code/gml_GlobalScript_scr_iso_fine.gml": script("scr_iso_fine", "iso_marker_fine")})
        code, log, data = self.compile()
        self.assertEqual(code, 0, log)
        self.assertIn("[DR] ERROR sprite spr_iso_bad: can't read", log)
        self.assertIn(b"iso_marker_good", data)
        self.assertIn(b"iso_marker_fine", data)

    def test_only_broken_mods_fails(self):
        self.mod("Broken", {"code/gml_GlobalScript_scr_iso_bad.gml": "function scr_iso_bad( {\n"})
        code, log, data = self.compile()
        self.assertNotEqual(code, 0, log)
        self.assertEqual(data, b"")


if __name__ == "__main__":
    unittest.main()
