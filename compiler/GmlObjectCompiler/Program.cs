// usage: GmlObjectCompiler [--live] <data.win> <out dir> <snippet.gml>...
//        GmlObjectCompiler --profile <profile.txt> --names <names.txt> <out dir> <snippet.gml>...
//        GmlObjectCompiler --decompile --profile <profile.txt> --names <names.txt> <out dir> <object.gmlo>...
// Each snippet file compiles to <out dir>/<stem>.gmlo. The code entry name is gml_GlobalScript_<stem>
// unless the stem already starts with gml_. The data.win is only the compile context (asset names,
// scripts, GMS version); it is not modified.
// --live compiles through the live compile context (LiveContext.cs) instead, with the data.win's
// names standing in for the runner's (DataWinNames) and only its code generation profile taken
// from the data.win: the output must be identical (compiler/tests/test_gml_live_context.py).
// --profile/--names use the live compile context with no data.win at all: a code generation
// profile (CodegenProfile text, as cached in game) and a names file (NamesFile.cs) standing in for
// the runner. --decompile turns linkable objects back into GML the way the game's live decompiler
// does (ObjectDecompiler.cs, ROADMAP 68), writing <out dir>/<stem>.gml
// (compiler/tests/test_gml_decompile.py).
using System;
using System.Collections.Generic;
using System.IO;
using GmlObjectCompiler;
using UndertaleModLib;

bool live = false, decompile = false;
string profilePath = null, namesPath = null;
var rest = new List<string>();
for (int i = 0; i < args.Length; i++)
{
    if (args[i] == "--live") live = true;
    else if (args[i] == "--decompile") decompile = true;
    else if (args[i] == "--profile" && i + 1 < args.Length) profilePath = args[++i];
    else if (args[i] == "--names" && i + 1 < args.Length) namesPath = args[++i];
    else rest.Add(args[i]);
}
bool standalone = profilePath != null;
if ((standalone && (namesPath == null || rest.Count < 2)) || (!standalone && (decompile || rest.Count < 3)))
{
    Console.Error.WriteLine("usage: GmlObjectCompiler [--live] <data.win> <out dir> <snippet.gml>...\n" +
                            "       GmlObjectCompiler [--decompile] --profile <profile.txt> --names <names.txt> <out dir> <file>...");
    return 2;
}
Func<string, string, GmlObject> compile;
string outDir;
int first;
CodegenProfile profile = null;
NamesFile names = null;
if (standalone)
{
    profile = CodegenProfile.Parse(File.ReadAllText(profilePath));
    names = NamesFile.Load(namesPath);
    compile = LiveContext.Create(profile, names, names).Compile;
    outDir = rest[0];
    first = 1;
    Console.WriteLine($"context profile {Path.GetFileName(profilePath)}: GMS {profile.Version}, bytecode {profile.Bytecode}, names {Path.GetFileName(namesPath)}{(decompile ? ", decompile" : "")}");
}
else
{
    UndertaleData data;
    using (var fs = File.OpenRead(rest[0]))
        data = UndertaleIO.Read(fs, (_, _) => { }, _ => { });
    bool yyc = data.IsYYC();
    ObjectCompiler.PrepareContext(data);
    Console.WriteLine($"context {Path.GetFileName(rest[0])}: {(yyc ? "YYC" : "VM")}, GMS {data.GeneralInfo.Major}.{data.GeneralInfo.Minor}.{data.GeneralInfo.Release}, bytecode {data.GeneralInfo.BytecodeVersion}{(live ? ", live names (data.win stand-in)" : "")}");
    compile = (name, source) => ObjectCompiler.Compile(data, name, source);
    if (live)
    {
        // The profile goes through its text form, as it does through the in-game cache.
        var p = CodegenProfile.Parse(CodegenProfile.FromData(data, yyc).ToText());
        compile = LiveContext.Create(p, new DataWinNames(data)).Compile;
    }
    outDir = rest[1];
    first = 2;
}
Directory.CreateDirectory(outDir);
int failed = 0;
for (int i = first; i < rest.Count; i++)
{
    string stem = Path.GetFileNameWithoutExtension(rest[i]);
    try
    {
        if (decompile)
        {
            var obj = GmlObject.Parse(File.ReadAllText(rest[i]));
            string gml = ObjectDecompiler.Decompile(profile, names, names, obj);
            string outPath = Path.Combine(outDir, stem + ".gml");
            File.WriteAllText(outPath, gml);
            Console.WriteLine($"{stem}: {obj.Code.Length} bytes -> {gml.Length} characters of GML -> {outPath}");
        }
        else
        {
            string name = stem.StartsWith("gml_", StringComparison.Ordinal) ? stem : "gml_GlobalScript_" + stem;
            var obj = compile(name, File.ReadAllText(rest[i]));
            string outPath = Path.Combine(outDir, stem + ".gmlo");
            File.WriteAllText(outPath, obj.ToText());
            Console.WriteLine($"{stem}: {obj.Code.Length} bytes, {obj.Relocs.Count} relocations, {obj.Locals} locals -> {outPath}");
        }
    }
    catch (Exception e)
    {
        failed++;
        Console.Error.WriteLine($"{stem}: {e.GetType().Name}: {e.Message}");
    }
}
return failed == 0 ? 0 : 1;
