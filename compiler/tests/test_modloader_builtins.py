#!/usr/bin/env python3
"""ModHost's mod storage built-ins in the compilers (ROADMAP 47, docs/mod_storage.md).

    python3 -m unittest compiler.tests.test_modloader_builtins -v      (from the repo root)

- The C++ table (modloader/modhost/source/GmlBuiltins.cpp, kBuiltins) and the C# list
  (compiler/GmlObjectCompiler/GmlObject.cs, ModloaderBuiltins) name the same functions with the
  same argument counts.
- LooseModCompiler (`compiler/build.sh linux-x64`) compiles a loose GML call to them as call.i with
  a FUNC entry, not as a variable call, and warns when the install has no ModHost.dll.
- GmlObjectCompiler (the runtime-GML compiler; `dotnet build -c Release compiler/GmlObjectCompiler
  -o compiler/build/gmlobj`) emits func relocations for them against a VM and a YYC data.win.
The compiler tests are skipped when a build or a game (DELTARUNE_DIR, DEM_DIR) is missing.
"""
import os, re, shutil, struct, subprocess, tempfile, unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
CPP = os.path.join(REPO, "modloader", "modhost", "source", "GmlBuiltins.cpp")
CS = os.path.join(REPO, "compiler", "GmlObjectCompiler", "GmlObject.cs")
LOOSE = os.path.join(REPO, "compiler", "build", "linux-x64", "LooseModCompiler")
GMLOBJ = os.path.join(REPO, "compiler", "build", "gmlobj", "GmlObjectCompiler")
SCRIPT = os.path.join(REPO, "modloader", "tools", "ImportLooseMod.csx")
GAME = os.environ.get("DELTARUNE_DIR", "/mnt/steamdrive/SteamLibrary/steamapps/common/DELTARUNE")
DEM = os.environ.get("DEM_DIR", "/mnt/steamdrive/Games/Dwarf.Eats.Mountain.v1.1.0/game")
LAUNCHER_WIN = os.path.join(GAME, "data.win")
DEM_WIN = os.path.join(DEM, "data.win")

SNIPPET = ('var _a = modloader_config_path("Mod"), _b = modloader_data_dir("Mod"), _c = modloader_log_dir("Mod");\n'
           'show_debug_message(_a + _b + _c);\n')


def text(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def cpp_list():
    body = text(CPP).split("kBuiltins[] = {", 1)[1].split("};", 1)[0]
    return re.findall(r'\{\s*"(\w+)",\s*(-?\d+),', body)


def cs_list():
    body = text(CS).split("ModloaderBuiltins =", 1)[1].split("};", 1)[0]
    return re.findall(r'\("(\w+)",\s*(-?\d+)\)', body)


def chunks(d):
    out, pos = {}, 8
    while pos < len(d):
        out[d[pos:pos + 4].decode()] = (pos + 8, struct.unpack_from("<I", d, pos + 4)[0])
        pos += 8 + struct.unpack_from("<I", d, pos + 4)[0]
    return out


def names(d, chunk, stride, skip=0, count=None):
    """Names of FUNC/VARI entries (bytecode 17: u32 name -> string body, fixed-size records)."""
    o, size = chunks(d)[chunk]
    out, p = [], o + skip
    end = o + skip + count * stride if count is not None else o + size
    while p + stride <= end:
        s = struct.unpack_from("<I", d, p)[0]
        n = struct.unpack_from("<I", d, s - 4)[0] if 4 <= s < len(d) else 0
        if not (0 < n < 256 and s + n <= len(d)):
            break
        out.append(d[s:s + n].decode("utf-8", "replace"))
        p += stride
    return out


class ListsInSyncTest(unittest.TestCase):
    def test_same_names_and_argc(self):
        cpp, cs = cpp_list(), cs_list()
        self.assertEqual(len(cpp), 3, cpp)
        self.assertEqual(cpp, cs)
        for name, _ in cpp:
            self.assertTrue(name.startswith("modloader_"), name)


@unittest.skipUnless(os.path.isfile(LAUNCHER_WIN), "DELTARUNE not found (set DELTARUNE_DIR)")
@unittest.skipUnless(os.path.isfile(LOOSE), "run compiler/build.sh linux-x64 first")
class LooseModCompilerTest(unittest.TestCase):
    def run_compiler(self, with_modhost):
        tmp = tempfile.mkdtemp(prefix="modloader_builtins_")
        self.addCleanup(shutil.rmtree, tmp, True)
        mods = os.path.join(tmp, "mods")
        code = os.path.join(mods, "StorageMod", "code")
        os.makedirs(code)
        os.makedirs(os.path.join(mods, "aurie"))
        if with_modhost:
            open(os.path.join(mods, "aurie", "ModHost.dll"), "wb").close()
        with open(os.path.join(code, "gml_GlobalScript_scr_storage_test.gml"), "w") as f:
            f.write("function scr_storage_test() {\n" + SNIPPET + "}\n")
        out = os.path.join(tmp, "out.bin")
        open(out, "wb").close()
        env = dict(os.environ, DR_MOD_DIRS=os.path.join(mods, "StorageMod"), DR_OUT_PIPE=out)
        proc = subprocess.run([LOOSE, "load", LAUNCHER_WIN, "-s", SCRIPT], env=env,
                              capture_output=True, text=True, timeout=600)
        log = proc.stdout + proc.stderr
        self.assertEqual(proc.returncode, 0, log)
        with open(out, "rb") as f:
            blob = f.read()
        return blob[8:8 + struct.unpack_from("<q", blob, 0)[0]], log

    def test_calls_compile_to_func_entries(self):
        data, log = self.run_compiler(with_modhost=True)
        o, _ = chunks(data)["FUNC"]
        funcs = names(data, "FUNC", 12, skip=4, count=struct.unpack_from("<I", data, o)[0])
        for name, _ in cs_list():
            self.assertIn(name, funcs)
        variables = names(data, "VARI", 20, skip=12)
        self.assertTrue(variables, "VARI parse")
        for name, _ in cs_list():
            self.assertNotIn(name, variables, "compiled as a variable call")
        self.assertNotIn("is missing", log)

    def test_warns_without_modhost(self):
        _, log = self.run_compiler(with_modhost=False)
        self.assertIn("[DR] WARN mod code calls modloader_config_path, modloader_data_dir, modloader_log_dir", log)
        self.assertIn("ModHost.dll is missing", log)


@unittest.skipUnless(os.path.isfile(GMLOBJ), "build compiler/build/gmlobj first")
class RuntimeCompilerTest(unittest.TestCase):
    def compile(self, data_win):
        tmp = tempfile.mkdtemp(prefix="modloader_builtins_rt_")
        self.addCleanup(shutil.rmtree, tmp, True)
        src = os.path.join(tmp, "storage_rt.gml")
        with open(src, "w") as f:
            f.write(SNIPPET)
        proc = subprocess.run([GMLOBJ, data_win, tmp, src], capture_output=True, text=True, timeout=600)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        return text(os.path.join(tmp, "storage_rt.gmlo"))

    def check(self, gmlo):
        funcs = re.findall(r"^reloc \d+ func (\S+)$", gmlo, re.M)
        for name, _ in cs_list():
            self.assertIn(name, funcs)
        self.assertNotRegex(gmlo, r"reloc \d+ var \d+ modloader_")

    @unittest.skipUnless(os.path.isfile(LAUNCHER_WIN), "DELTARUNE not found (set DELTARUNE_DIR)")
    def test_vm(self):
        self.check(self.compile(LAUNCHER_WIN))

    @unittest.skipUnless(os.path.isfile(DEM_WIN), "Dwarf Eats Mountain not found (set DEM_DIR)")
    def test_yyc(self):
        self.check(self.compile(DEM_WIN))


if __name__ == "__main__":
    unittest.main()
