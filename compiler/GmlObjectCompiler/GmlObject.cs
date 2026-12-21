// GML snippet -> linkable object (.gmlo). The bytecode is Underanalyzer's output, encoded the way
// UndertaleModLib writes it, except that every reference operand is left unresolved and listed in
// a relocation table instead of a data.win reference chain:
//   var    operand word keeps the reference-type bits (0xF8000000); the linker ORs in the id
//   func   operand word is 0, and the linker writes the whole id; for pushref (GMS 2024+) the word
//          keeps the asset type in its top byte and the linker writes the id into the low 24 bits
//   string operand word is the compile-time STRG index; the linker writes the runtime string index
// The runner-side rules are in compiler/RUNTIME_COMPILER.md ("Load-time operand fixup" and
// "YYC: running linked bytecode"); compiler/tools/gml_object.py reads the same format.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text;
using Underanalyzer.Decompiler;
using UndertaleModLib;
using UndertaleModLib.Compiler;
using UndertaleModLib.Decompiler;
using UndertaleModLib.Models;

namespace GmlObjectCompiler;

public sealed record Reloc(int Offset, string Kind, string Name, int InstType = 0);

/// <summary>A function declared in the snippet (<c>function</c>, constructor, or a <c>static</c>/anonymous
/// method): a child code entry inside the parent's buffer, entered at byte <paramref name="Offset"/>.</summary>
public sealed record Child(string Name, int Offset, uint Locals, uint Args, bool Constructor);

public sealed class GmlObject
{
    public string Name;
    public uint Locals, Args;
    public byte[] Code;
    public List<Reloc> Relocs = new();
    public List<string> LocalNames = new();
    public List<Child> Children = new();

    static string Escape(string s) => s.Replace("\\", "\\\\").Replace("\n", "\\n").Replace("\r", "\\r").Replace("\t", "\\t");

    static string Unescape(string s)
    {
        var sb = new StringBuilder(s.Length);
        for (int i = 0; i < s.Length; i++)
        {
            if (s[i] != '\\' || i + 1 == s.Length) { sb.Append(s[i]); continue; }
            char c = s[++i];
            sb.Append(c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c);
        }
        return sb.ToString();
    }

    /// <summary>
    /// Parses the text form (<see cref="ToText"/>; the same grammar as gmlo::Parse in
    /// modloader/include/gmlo_object.hpp, which also writes objects unlinked from a running game).
    /// Every relocation and child must lie inside the code; anything malformed throws.
    /// </summary>
    public static GmlObject Parse(string text)
    {
        var obj = new GmlObject();
        var code = new List<uint>();
        bool header = false, end = false;
        foreach (var raw in text.Split('\n'))
        {
            var line = raw.TrimEnd('\r');
            if (line.Length == 0) continue;
            if (end) break;
            int sp = line.IndexOf(' ');
            string key = sp < 0 ? line : line[..sp], rest = sp < 0 ? "" : line[(sp + 1)..];
            if (key == "GMLO") { header = rest is "1" or "2"; if (!header) throw new InvalidDataException("unsupported GMLO version " + rest); continue; }
            if (!header) throw new InvalidDataException("missing GMLO header");
            switch (key)
            {
                case "name": obj.Name = rest; break;
                case "locals": obj.Locals = uint.Parse(rest, System.Globalization.CultureInfo.InvariantCulture); break;
                case "args": obj.Args = uint.Parse(rest, System.Globalization.CultureInfo.InvariantCulture); break;
                case "local": obj.LocalNames.Add(rest); break;
                case "code":
                    foreach (var w in rest.Split(' ', StringSplitOptions.RemoveEmptyEntries))
                        code.Add(uint.Parse(w, System.Globalization.NumberStyles.HexNumber, System.Globalization.CultureInfo.InvariantCulture));
                    break;
                case "reloc":
                {
                    var f = rest.Split(' ', 3);
                    if (f.Length < 3) throw new InvalidDataException("bad reloc: " + line);
                    int offset = int.Parse(f[0], System.Globalization.CultureInfo.InvariantCulture);
                    if (f[1] == "var")
                    {
                        var v = f[2].Split(' ', 2);
                        if (v.Length < 2) throw new InvalidDataException("bad var reloc: " + line);
                        obj.Relocs.Add(new Reloc(offset, "var", v[1], int.Parse(v[0], System.Globalization.CultureInfo.InvariantCulture)));
                    }
                    else if (f[1] is "func" or "string") obj.Relocs.Add(new Reloc(offset, f[1], Unescape(f[2])));
                    else throw new InvalidDataException("unknown reloc kind " + f[1]);
                    break;
                }
                case "child":
                {
                    var f = rest.Split(' ');
                    if (f.Length != 5) throw new InvalidDataException("bad child: " + line);
                    var u = f.Take(4).Select(x => uint.Parse(x, System.Globalization.CultureInfo.InvariantCulture)).ToArray();
                    obj.Children.Add(new Child(f[4], (int)u[0], u[1], u[2], u[3] != 0));
                    break;
                }
                case "end": end = true; break;
            }
        }
        if (!end) throw new InvalidDataException("missing end");
        obj.Code = new byte[code.Count * 4];
        for (int i = 0; i < code.Count; i++) BitConverter.TryWriteBytes(obj.Code.AsSpan(i * 4), code[i]);
        foreach (var r in obj.Relocs)
            if (r.Offset < 0 || r.Offset % 4 != 0 || r.Offset / 4 + 1 >= code.Count) throw new InvalidDataException($"reloc at {r.Offset} outside the code");
        foreach (var c in obj.Children)
            if (c.Offset < 0 || c.Offset % 4 != 0 || c.Offset / 4 >= code.Count) throw new InvalidDataException("child outside the code: " + c.Name);
        return obj;
    }

    /// <summary>Text form: one record per line, see compiler/RUNTIME_COMPILER.md ("Linkable objects").</summary>
    public string ToText()
    {
        var sb = new StringBuilder();
        // Version 2 only adds "child" records. Objects without children stay version 1, so older
        // linkers keep accepting them and reject (instead of mislinking) objects that need children.
        sb.Append(Children.Count > 0 ? "GMLO 2\n" : "GMLO 1\n");
        sb.Append($"name {Name}\nlocals {Locals}\nargs {Args}\n");
        foreach (var l in LocalNames) sb.Append($"local {l}\n");
        foreach (var c in Children) sb.Append($"child {c.Offset} {c.Locals} {c.Args} {(c.Constructor ? 1 : 0)} {c.Name}\n");
        sb.Append("code");
        for (int i = 0; i < Code.Length; i += 4) sb.Append($" {BitConverter.ToUInt32(Code, i):x8}");
        sb.Append('\n');
        foreach (var r in Relocs)
            sb.Append(r.Kind == "var" ? $"reloc {r.Offset} var {r.InstType} {r.Name}\n" : $"reloc {r.Offset} {r.Kind} {Escape(r.Name)}\n");
        sb.Append("end\n");
        return sb.ToString();
    }
}

public static class ObjectCompiler
{
    static readonly FieldInfo WriterData = typeof(UndertaleWriter).GetField("undertaleData", BindingFlags.NonPublic | BindingFlags.Instance)
        ?? throw new MissingFieldException("UndertaleWriter.undertaleData");

    /// <summary>
    /// GML built-ins that ModHost registers at run time (mod storage, docs/mod_storage.md): name and
    /// argument count. The C++ half is kBuiltins in modloader/modhost/source/GmlBuiltins.cpp;
    /// compiler/tests/test_modloader_builtins.py keeps the two lists equal.
    /// </summary>
    public static readonly (string Name, int Argc)[] ModloaderBuiltins =
    {
        ("modloader_config_path", 1),
        ("modloader_data_dir", 1),
        ("modloader_log_dir", 1),
    };

    /// <summary>
    /// Declares <see cref="ModloaderBuiltins"/> in UTMT's built-in list, so calls to them compile to
    /// call.i plus a FUNC entry (resolved by the runner at load) instead of a variable call (callv),
    /// which fails at run time. Safe to call more than once.
    /// </summary>
    public static void DefineModloaderBuiltins(UndertaleData data)
    {
        data.BuiltinList ??= new BuiltinList(data);
        foreach (var (name, argc) in ModloaderBuiltins)
            data.BuiltinList.Functions.TryAdd(name, new FunctionInfo(name, argc));
    }

    /// <summary>The <see cref="ModloaderBuiltins"/> that compiled code in <paramref name="data"/> calls (FUNC entries).</summary>
    public static List<string> UsedModloaderBuiltins(UndertaleData data) =>
        ModloaderBuiltins.Select(b => b.Name).Where(n => data.Functions?.ByName(n) != null).ToList();

    /// <summary>
    /// Makes <paramref name="data"/> usable as a compile context. A YYC data.win has no
    /// CODE/VARI/FUNC chunks, so empty ones are added, and every script function listed in SCPT
    /// (gml_Script_X) is declared as global function X so calls to it compile to call.i.
    /// On both runner types the ModHost built-ins are declared (<see cref="DefineModloaderBuiltins"/>).
    /// </summary>
    public static void PrepareContext(UndertaleData data)
    {
        DefineModloaderBuiltins(data);
        if (!data.IsYYC()) return;
        void Add(UndertaleChunk c) { data.FORM.Chunks[c.Name] = c; data.FORM.ChunksTypeDict[c.GetType()] = c; }
        Add(new UndertaleChunkCODE());
        Add(new UndertaleChunkVARI());
        Add(new UndertaleChunkFUNC());
        data.BuiltinList ??= new BuiltinList(data);
        GlobalDecompileContext.BuildGlobalFunctionCache(data);
        const string prefix = "gml_Script_";
        foreach (var script in data.Scripts)
        {
            string name = script?.Name?.Content;
            if (name is null || !name.StartsWith(prefix, StringComparison.Ordinal) || name.Contains('@')) continue;
            string shortName = name[prefix.Length..];
            if (data.GlobalFunctions.FunctionNameExists(shortName)) continue;
            var fn = new UndertaleFunction { Name = data.Strings.MakeString(name, out int sid), NameStringID = sid };
            data.Functions.Add(fn);
            data.GlobalFunctions.DefineFunction(shortName, fn);
        }
    }

    /// <summary>Compiles <paramref name="source"/> as code entry <paramref name="name"/> (a gml_GlobalScript_* or
    /// gml_Object_* name selects the script kind) and returns the unlinked object. <paramref name="context"/>
    /// overrides the name lookups (LiveContext.cs: names from the running game); by default the names
    /// are <paramref name="data"/>'s.</summary>
    public static GmlObject Compile(UndertaleData data, string name, string source, GlobalDecompileContext context = null)
    {
        // Pass the prepared function table: a fresh GlobalDecompileContext rebuilds it from CODE/FUNC
        // and would drop the YYC script declarations PrepareContext added.
        if (context is null && data.GlobalFunctions is null) GlobalDecompileContext.BuildGlobalFunctionCache(data);
        var group = new CodeImportGroup(data, context ?? new GlobalDecompileContext(data, data.GlobalFunctions)) { AutoCreateAssets = false };
        group.QueueReplace(name, source);
        var result = group.Import(false);
        if (!result.Successful) throw new InvalidDataException("compile failed: " + result.PrintAllErrors(false));
        var code = data.Code.ByName(name);

        var obj = new GmlObject { Name = name, Locals = code.LocalsCount, Args = code.ArgumentsCount };
        // Function declarations become child entries that share this buffer (a child's Offset is a
        // byte offset into it). The linker gives each child a runner script, and push.i/call.i
        // relocations to the child's gml_Script_* name resolve to that script's id. Constructors are
        // flagged on the SCPT entry (UndertaleScript.IsConstructor); the runner turns that into the
        // method's constructor bit, which `new` checks.
        foreach (var child in code.ChildEntries)
        {
            bool ctor = data.Scripts.Any(s => s?.Code == child && s.IsConstructor);
            obj.Children.Add(new Child(child.Name.Content, (int)child.Offset, child.LocalsCount, child.ArgumentsCount, ctor));
        }
        var locals = data.CodeLocals?.ByName(name);
        if (locals != null) obj.LocalNames.AddRange(locals.Locals.Select(l => l.Name.Content));

        // push.s serializes its string by index through STRG's index dictionary, which
        // UndertaleWriter only builds while saving a whole data.win.
        var strg = data.FORM.Chunks.TryGetValue("STRG", out var strgChunk) ? strgChunk as IUndertaleListChunk : null;
        strg?.GenerateIndexDict();
        try { EncodeInstructions(data, code, obj); }
        finally { strg?.ClearIndexDict(); }
        return obj;
    }

    static void EncodeInstructions(UndertaleData data, UndertaleCode code, GmlObject obj)
    {
        using var ms = new MemoryStream();
        var starts = new HashSet<int>();
        using (var w = new UndertaleWriter(ms))
        {
            WriterData.SetValue(w, data);
            foreach (var instr in code.Instructions)
            {
                int at = (int)ms.Position;
                starts.Add(at);
                instr.Serialize(w);
                w.Flush();
                int operand = at + 4;
                if (instr.ValueVariable is UndertaleVariable v)
                {
                    obj.Relocs.Add(new Reloc(at, "var", v.Name.Content, (int)v.InstanceType));
                    Patch(ms, operand, ReadU32(ms, operand) & 0xF8000000u);
                }
                else if (instr.ValueFunction is UndertaleFunction f)
                {
                    obj.Relocs.Add(new Reloc(at, "func", f.Name.Content));
                    // pushref (GMS 2024+) keeps the asset type in the operand's top byte; the
                    // linker fills the low 24 bits. Every other function operand gets the whole id.
                    Patch(ms, operand, IsPushRef(ReadU32(ms, at)) ? ReadU32(ms, operand) & 0xFF000000u : 0);
                }
                else if (instr.ValueString?.Resource is UndertaleString s)
                    obj.Relocs.Add(new Reloc(at, "string", s.Content));
                ms.Position = ms.Length;
            }
        }
        obj.Code = ms.ToArray();
        foreach (var c in obj.Children)
            if (!starts.Contains(c.Offset))
                throw new InvalidDataException($"{obj.Name}: child {c.Name} offset {c.Offset} is not an instruction start");
    }

    static uint ReadU32(MemoryStream ms, int at) => BitConverter.ToUInt32(ms.GetBuffer(), at);
    /// <summary>pushref: extended opcode -11 (0xFFF5) under opcode 0xFF.</summary>
    static bool IsPushRef(uint firstWord) => firstWord >> 24 == 0xFF && (firstWord & 0xFFFF) == 0xFFF5;
    static void Patch(MemoryStream ms, int at, uint value) => BitConverter.TryWriteBytes(ms.GetBuffer().AsSpan(at, 4), value);
}
