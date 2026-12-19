// usage: GmlObjectCompiler [--live] <data.win> <out dir> <snippet.gml>...
// Each snippet file compiles to <out dir>/<stem>.gmlo. The code entry name is gml_GlobalScript_<stem>
// unless the stem already starts with gml_. The data.win is only the compile context (asset names,
// scripts, GMS version); it is not modified.
// --live compiles through the live compile context (LiveContext.cs) instead, with the data.win's
// names standing in for the runner's (DataWinNames) and only its code generation profile taken
// from the data.win: the output must be identical (compiler/tests/test_gml_live_context.py).
using System;
using System.IO;
using GmlObjectCompiler;
using UndertaleModLib;

bool live = args.Length > 0 && args[0] == "--live";
if (live) args = args[1..];
if (args.Length < 3)
{
    Console.Error.WriteLine("usage: GmlObjectCompiler [--live] <data.win> <out dir> <snippet.gml>...");
    return 2;
}
UndertaleData data;
using (var fs = File.OpenRead(args[0]))
    data = UndertaleIO.Read(fs, (_, _) => { }, _ => { });
bool yyc = data.IsYYC();
ObjectCompiler.PrepareContext(data);
Console.WriteLine($"context {Path.GetFileName(args[0])}: {(yyc ? "YYC" : "VM")}, GMS {data.GeneralInfo.Major}.{data.GeneralInfo.Minor}.{data.GeneralInfo.Release}, bytecode {data.GeneralInfo.BytecodeVersion}{(live ? ", live names (data.win stand-in)" : "")}");
Func<string, string, GmlObject> compile = (name, source) => ObjectCompiler.Compile(data, name, source);
if (live)
{
    // The profile goes through its text form, as it does through the in-game cache.
    var profile = CodegenProfile.Parse(CodegenProfile.FromData(data, yyc).ToText());
    compile = LiveContext.Create(profile, new DataWinNames(data)).Compile;
}
Directory.CreateDirectory(args[1]);
int failed = 0;
for (int i = 2; i < args.Length; i++)
{
    string stem = Path.GetFileNameWithoutExtension(args[i]);
    string name = stem.StartsWith("gml_", StringComparison.Ordinal) ? stem : "gml_GlobalScript_" + stem;
    try
    {
        var obj = compile(name, File.ReadAllText(args[i]));
        string outPath = Path.Combine(args[1], stem + ".gmlo");
        File.WriteAllText(outPath, obj.ToText());
        Console.WriteLine($"{stem}: {obj.Code.Length} bytes, {obj.Relocs.Count} relocations, {obj.Locals} locals -> {outPath}");
    }
    catch (Exception e)
    {
        failed++;
        Console.Error.WriteLine($"{stem}: {e.Message}");
    }
}
return failed == 0 ? 0 : 1;
