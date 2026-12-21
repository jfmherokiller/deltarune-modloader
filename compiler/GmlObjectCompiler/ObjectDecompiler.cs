// Linkable object (.gmlo) -> GML (live decompilation, ROADMAP 68). The reverse of ObjectCompiler:
// RunnerEditor unlinks the bytecode a running VM game holds for a script or event
// (modloader/include/gmlo_unlink.hpp: every reference operand becomes a named relocation again),
// and this turns that object into GML with Underanalyzer's decompiler.
//
// Underanalyzer decompiles an UndertaleModLib code entry, and UndertaleModLib normally builds
// those from a whole data.win. Here the code entry is built from the object alone, on the same
// synthetic UndertaleData as the live compile context (LiveContext.cs): its instructions are read
// by UndertaleModLib's own instruction reader from the object's bytes, and each relocation sets
// the instruction's variable, function or string by name. Children become child code entries at
// their offsets, so function declarations decompile as declarations. Names of assets used as
// values come from IRunnerAssetNames (in game: the runner's *_get_name built-ins); without one
// they stay numbers, which is the same value to the running game. No data.win is read here.
//
// The result is semantically equivalent GML, not the original source: comments, formatting, the
// names of locals the compiler discarded, macros and enum names are gone.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using Underanalyzer;
using Underanalyzer.Decompiler;
using UndertaleModLib;
using UndertaleModLib.Decompiler;
using UndertaleModLib.Models;

namespace GmlObjectCompiler;

/// <summary>Asset index -> name, for asset ids used as values in decompiled code.</summary>
public interface IRunnerAssetNames
{
    /// <summary>The asset's name, or null if there is none (or it cannot be asked now).</summary>
    string AssetName(AssetType type, int index);
}

public static class ObjectDecompiler
{
    /// <summary>Largest bytecode accepted (the runner side caps it at the same 4 MiB).</summary>
    public const int MaxCodeBytes = 4 << 20;

    static readonly FieldInfo ReaderData = typeof(UndertaleReader).GetField("undertaleData", BindingFlags.NonPublic | BindingFlags.Instance)
        ?? throw new MissingFieldException("UndertaleReader.undertaleData");

    /// <summary>Decompiles <paramref name="obj"/> against a fresh live context made from
    /// <paramref name="profile"/> and the runner's names. Throws InvalidDataException for an object
    /// that does not describe valid bytecode, and Underanalyzer's exception if it cannot decompile.</summary>
    public static string Decompile(CodegenProfile profile, IRunnerNames names, IRunnerAssetNames assets, GmlObject obj, IDecompileSettings settings = null)
    {
        // A fresh synthetic context per call: decompiling adds code entries, variables and strings,
        // which must not leak into later compiles.
        var context = LiveContext.Create(profile, names, assets);
        // UndertaleModLib's game-specific decompiler data (built-in argument types, and the
        // game's own macros/enums) is selected by the game's GEN8 names, as for a loaded data.win.
        var g = context.Data.GeneralInfo;
        if (profile.Name != null) g.Name = context.Data.Strings.MakeString(profile.Name);
        if (profile.DisplayName != null) g.DisplayName = context.Data.Strings.MakeString(profile.DisplayName);
        GameSpecificResolver.Initialize(context.Data);
        UndertaleCode code = BuildCode(context, obj);
        return new DecompileContext(context.Context, code, settings ?? new DecompileSettings()).DecompileToString();
    }

    /// <summary>The UndertaleModLib code entry (with children) that <paramref name="obj"/> describes.</summary>
    public static UndertaleCode BuildCode(LiveContext context, GmlObject obj)
    {
        var data = context.Data;
        if (string.IsNullOrEmpty(obj.Name) || !obj.Name.StartsWith("gml_", StringComparison.Ordinal))
            throw new InvalidDataException("object has no gml_ code entry name");
        if (obj.Code is null || obj.Code.Length == 0) throw new InvalidDataException("object has no bytecode");
        if (obj.Code.Length % 4 != 0 || obj.Code.Length > MaxCodeBytes) throw new InvalidDataException($"bad bytecode length {obj.Code.Length}");
        if (obj.Args > 0x7FFF) throw new InvalidDataException("bad argument count");

        var root = new UndertaleCode
        {
            Name = data.Strings.MakeString(obj.Name),
            Length = (uint)obj.Code.Length,
            LocalsCount = obj.Locals,
            ArgumentsCount = (ushort)obj.Args,
        };
        var at = new Dictionary<int, UndertaleInstruction>();
        using (var ms = new MemoryStream(obj.Code, writable: false))
        {
            var reader = new UndertaleReader(ms, (_, _) => { }, _ => { });
            ReaderData.SetValue(reader, data);
            reader.InitializePools();
            while (reader.Position < obj.Code.Length)
            {
                int offset = (int)reader.Position;
                UndertaleInstruction instr;
                try { instr = reader.ReadUndertaleObject<UndertaleInstruction>(); }
                catch (Exception e)
                {
                    throw new InvalidDataException($"bytecode at byte {offset}: {e.Message}");
                }
                if (reader.Position > obj.Code.Length) throw new InvalidDataException($"instruction at byte {offset} runs past the end");
                at[offset] = instr;
                root.Instructions.Add(instr);
            }
        }

        var variables = new Dictionary<(string, int), UndertaleVariable>();
        var functions = (GlobalFunctions)context.Context.GlobalFunctions;
        var childNames = new HashSet<string>(obj.Children.Select(c => c.Name));
        foreach (var r in obj.Relocs)
        {
            if (!at.TryGetValue(r.Offset, out var instr)) throw new InvalidDataException($"relocation at byte {r.Offset} is not on an instruction");
            if (string.IsNullOrEmpty(r.Name) && r.Kind != "string") throw new InvalidDataException($"relocation at byte {r.Offset} has no name");
            switch (r.Kind)
            {
                case "var":
                    if (!TakesVariable(instr)) throw new InvalidDataException($"variable relocation at byte {r.Offset} on {instr.Kind}");
                    if (!variables.TryGetValue((r.Name, r.InstType), out var v))
                    {
                        var name = data.Strings.MakeString(r.Name, out int sid);
                        v = new UndertaleVariable
                        {
                            Name = name, NameStringID = sid,
                            InstanceType = (UndertaleInstruction.InstanceType)r.InstType,
                            VarID = r.InstType == (int)UndertaleInstruction.InstanceType.Builtin ? (int)UndertaleInstruction.InstanceType.Builtin : sid,
                        };
                        data.Variables.Add(v);
                        variables[(r.Name, r.InstType)] = v;
                    }
                    instr.ValueVariable = v;
                    break;
                case "func":
                    if (!TakesFunction(instr)) throw new InvalidDataException($"function relocation at byte {r.Offset} on {instr.Kind}");
                    var f = data.Functions.EnsureDefined(r.Name, data.Strings);
                    instr.ValueFunction = f;
                    // Scripts the code calls or names: known to the decompiler as global functions,
                    // so they print as scr_foo(...) (children are matched by offset instead).
                    const string prefix = "gml_Script_";
                    if (r.Name.StartsWith(prefix, StringComparison.Ordinal) && !childNames.Contains(r.Name) &&
                        !functions.FunctionNameExists(r.Name[prefix.Length..]))
                        functions.DefineFunction(r.Name[prefix.Length..], f);
                    break;
                case "string":
                    if (instr.Kind != UndertaleInstruction.Opcode.Push || instr.Type1 != UndertaleInstruction.DataType.String)
                        throw new InvalidDataException($"string relocation at byte {r.Offset} on {instr.Kind}");
                    var s = data.Strings.MakeString(r.Name, out int stringId);
                    instr.ValueString = new UndertaleResourceById<UndertaleString, UndertaleChunkSTRG>(s, stringId);
                    break;
                default:
                    throw new InvalidDataException("unknown relocation kind " + r.Kind);
            }
        }
        // Every operand that names something must have been named.
        foreach (var (offset, instr) in at)
        {
            if (TakesVariable(instr) && instr.ValueVariable is null) throw new InvalidDataException($"unnamed variable operand at byte {offset}");
            if (instr.Kind == UndertaleInstruction.Opcode.Call && instr.ValueFunction is null) throw new InvalidDataException($"unnamed function call at byte {offset}");
            if (instr.Kind == UndertaleInstruction.Opcode.Push && instr.Type1 == UndertaleInstruction.DataType.String && instr.ValueString is null)
                throw new InvalidDataException($"unnamed string at byte {offset}");
        }

        data.Code.Add(root);
        foreach (var c in obj.Children)
        {
            if (!at.ContainsKey(c.Offset)) throw new InvalidDataException($"child {c.Name} does not start on an instruction");
            if (c.Args > 0x7FFF) throw new InvalidDataException("bad argument count");
            var child = new UndertaleCode
            {
                Name = data.Strings.MakeString(c.Name),
                Length = root.Length,
                Offset = (uint)c.Offset,
                ParentEntry = root,
                LocalsCount = c.Locals,
                ArgumentsCount = (ushort)c.Args,
            };
            root.ChildEntries.Add(child);
            data.Code.Add(child);
            data.Scripts.Add(new UndertaleScript { Name = data.Strings.MakeString(c.Name), Code = child, IsConstructor = c.Constructor });
        }
        return root;
    }

    static bool TakesVariable(UndertaleInstruction i) =>
        (i.Kind == UndertaleInstruction.Opcode.Pop && i.Type1 != UndertaleInstruction.DataType.Int16) ||
        (i.Kind is UndertaleInstruction.Opcode.Push or UndertaleInstruction.Opcode.PushLoc or UndertaleInstruction.Opcode.PushGlb or UndertaleInstruction.Opcode.PushBltn
            && i.Type1 == UndertaleInstruction.DataType.Variable);

    static bool TakesFunction(UndertaleInstruction i) =>
        i.Kind == UndertaleInstruction.Opcode.Call ||
        (i.Kind == UndertaleInstruction.Opcode.Push && i.Type1 == UndertaleInstruction.DataType.Int32) ||
        (i.Kind == UndertaleInstruction.Opcode.Break && i.Type1 == UndertaleInstruction.DataType.Int32);
}
