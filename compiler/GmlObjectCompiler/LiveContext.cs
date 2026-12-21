// Compile context from the running game (ROADMAP 44, compiler/RUNTIME_COMPILER.md "Live compile
// context"). Underanalyzer asks its IGameContext for names: is this a built-in function, a script,
// an asset, and which id does it have. LiveGameContext answers those from the live runner through
// IRunnerNames (in-game: native callbacks into GmlRuntime, which ask Code_Function_Find and
// asset_get_index), so names that only loose mods or plugins add (patched data.win, ModHost's
// modloader_* built-ins, functions declared by earlier runtime snippets) compile, and asset ids
// are the runtime ones.
//
// What the runner cannot tell is the code generation profile: the GameMaker version and the few
// data.win-wide flags Underanalyzer's code generation depends on (CodegenProfile). Loose mods never
// change it, so it is read once from the data.win on disk and cached; later runs need no data.win.
// The profile also carries the audio group names, which are compile-time constants with no runtime
// lookup by name.
//
// UndertaleModLib still does the encoding and the bookkeeping (strings, FUNC/VARI entries) on a
// synthetic UndertaleData that holds no game names. Its compile classes call some lookups on the
// concrete types rather than through the interfaces, so the live answers are fed into the shared
// tables (BuiltinList.Functions, GlobalFunctions) as they are found, keeping both paths consistent.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using Underanalyzer;
using Underanalyzer.Compiler;
using Underanalyzer.Decompiler;
using UndertaleModLib;
using UndertaleModLib.Compiler;
using UndertaleModLib.Decompiler;
using UndertaleModLib.Models;
using static UndertaleModLib.Util.AssetReferenceTypes;

namespace GmlObjectCompiler;

/// <summary>Name lookups against a running game (or something that stands in for one).</summary>
public interface IRunnerNames
{
    /// <summary>A built-in function of the runner, including ones added at run time (extensions, ModHost).</summary>
    bool IsBuiltinFunction(string name);
    /// <summary>A script by its exact script-table name (<c>scr_foo</c>, <c>gml_Script_scr_foo</c>); newest wins.</summary>
    bool TryGetScript(string name, out int index);
    /// <summary>A non-script asset: its index and GameMaker asset type (the <c>asset_get_type</c> value).</summary>
    bool TryGetAsset(string name, out int index, out int type);
}

/// <summary>
/// What code generation needs besides names: GameMaker version, bytecode version and data.win-wide
/// flags. Read from a data.win once (<see cref="FromData"/>), cached as text (<see cref="ToText"/>).
/// </summary>
public sealed class CodegenProfile
{
    public const string Header = "GMLPROFILE 1";
    public uint Major = 2, Minor, Release, Build;
    public UndertaleGeneralInfo.BranchType Branch;
    public byte Bytecode = 17;
    public bool ShortCircuit = true, ArrayCopyOnWrite, CodeLocals = true, Yyc;
    public List<string> AudioGroups = new();
    /// <summary>GEN8 name and display name: select UndertaleModLib's game-specific decompiler data
    /// (GameSpecificResolver; asset and macro names in decompiled code). Null in caches written
    /// before decompilation existed (ROADMAP 68), which are rebuilt when the data.win is there.</summary>
    public string Name, DisplayName;
    /// <summary>"size mtime-ticks" of the data.win it was read from (cache validation).</summary>
    public string Source = "";

    public string Version => $"{Major}.{Minor}.{Release}.{Build}";

    /// <summary>Profile of a data.win already prepared with <see cref="ObjectCompiler.PrepareContext"/>.</summary>
    public static CodegenProfile FromData(UndertaleData data, bool yyc)
    {
        var g = data.GeneralInfo;
        return new CodegenProfile
        {
            Major = g.Major, Minor = g.Minor, Release = g.Release, Build = g.Build, Branch = g.Branch,
            Bytecode = g.BytecodeVersion, ShortCircuit = data.ShortCircuit, ArrayCopyOnWrite = data.ArrayCopyOnWrite,
            CodeLocals = data.CodeLocals != null, Yyc = yyc,
            AudioGroups = data.AudioGroups?.Select(a => a?.Name?.Content ?? "").ToList() ?? new(),
            Name = g.Name?.Content ?? "", DisplayName = g.DisplayName?.Content ?? "",
        };
    }

    public string ToText()
    {
        var sb = new StringBuilder(Header + "\n");
        sb.Append($"source {Source}\nversion {Major} {Minor} {Release} {Build} {(int)Branch}\nbytecode {Bytecode}\n");
        sb.Append($"shortcircuit {(ShortCircuit ? 1 : 0)}\ncow {(ArrayCopyOnWrite ? 1 : 0)}\ncodelocals {(CodeLocals ? 1 : 0)}\nyyc {(Yyc ? 1 : 0)}\n");
        if (Name != null) sb.Append($"name {Name}\ndisplayname {DisplayName}\n");
        foreach (var a in AudioGroups) sb.Append($"audiogroup {a}\n");
        return sb.ToString();
    }

    public static CodegenProfile Parse(string text)
    {
        var lines = text.Replace("\r", "").Split('\n');
        if (lines.Length == 0 || lines[0] != Header) throw new InvalidDataException("not a " + Header + " file");
        var p = new CodegenProfile();
        static uint U(string s) => uint.Parse(s, CultureInfo.InvariantCulture);
        foreach (var line in lines.Skip(1))
        {
            int sp = line.IndexOf(' ');
            if (sp < 0) continue;
            string key = line[..sp], rest = line[(sp + 1)..];
            var f = rest.Split(' ');
            switch (key)
            {
                case "source": p.Source = rest; break;
                case "version":
                    p.Major = U(f[0]); p.Minor = U(f[1]); p.Release = U(f[2]); p.Build = U(f[3]);
                    p.Branch = (UndertaleGeneralInfo.BranchType)int.Parse(f[4], CultureInfo.InvariantCulture);
                    break;
                case "bytecode": p.Bytecode = byte.Parse(rest, CultureInfo.InvariantCulture); break;
                case "shortcircuit": p.ShortCircuit = rest == "1"; break;
                case "cow": p.ArrayCopyOnWrite = rest == "1"; break;
                case "codelocals": p.CodeLocals = rest == "1"; break;
                case "yyc": p.Yyc = rest == "1"; break;
                case "audiogroup": p.AudioGroups.Add(rest); break;
                case "name": p.Name = rest; break;
                case "displayname": p.DisplayName = rest; break;
            }
        }
        return p;
    }

    static string Stamp(string dataPath)
    {
        var fi = new FileInfo(dataPath);
        return fi.Exists ? $"{fi.Length} {fi.LastWriteTimeUtc.Ticks}" : null;
    }

    /// <summary>
    /// The profile for <paramref name="dataPath"/>: from <paramref name="cachePath"/> when it was made
    /// from this data.win (same size and time) or the data.win is gone, else read from the data.win
    /// and written to the cache. <paramref name="how"/> says which.
    /// </summary>
    public static CodegenProfile Load(string dataPath, string cachePath, out string how)
    {
        string stamp = string.IsNullOrEmpty(dataPath) ? null : Stamp(dataPath);
        if (!string.IsNullOrEmpty(cachePath) && File.Exists(cachePath))
        {
            try
            {
                var cached = Parse(File.ReadAllText(cachePath));
                // A cache without the game names predates decompilation: rebuild it if possible.
                if (stamp == null || (cached.Source == stamp && cached.Name != null)) { how = "cached"; return cached; }
            }
            catch (Exception) { /* rebuild below */ }
        }
        if (stamp == null) throw new FileNotFoundException("no code generation profile: no data.win at " + dataPath + " and no cache at " + cachePath);
        UndertaleData data;
        using (var fs = File.OpenRead(dataPath))
            data = UndertaleIO.Read(fs, (_, _) => { }, _ => { });
        bool yyc = data.IsYYC();   // before PrepareContext adds CODE
        ObjectCompiler.PrepareContext(data);
        var p = FromData(data, yyc);
        p.Source = stamp;
        how = "read from data.win";
        if (!string.IsNullOrEmpty(cachePath))
        {
            try
            {
                Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(cachePath)));
                File.WriteAllText(cachePath, p.ToText());
                how += ", cached";
            }
            catch (Exception e) { how += ", not cached (" + e.Message + ")"; }
        }
        return p;
    }
}

/// <summary>A compile context whose names come from an <see cref="IRunnerNames"/>. Not thread-safe; callers lock.</summary>
public sealed class LiveContext
{
    public UndertaleData Data { get; }
    public LiveGameContext Context { get; }
    public CodegenProfile Profile { get; }

    LiveContext(CodegenProfile profile, IRunnerNames names, IRunnerAssetNames assets)
    {
        Profile = profile;
        var data = UndertaleData.CreateNew();
        var g = data.GeneralInfo;
        g.Major = profile.Major; g.Minor = profile.Minor; g.Release = profile.Release; g.Build = profile.Build;
        g.Branch = profile.Branch;
        g.BytecodeVersion = profile.Bytecode;
        data.Rooms.Clear();   // CreateNew's room0 is not a game name
        data.ShortCircuit = profile.ShortCircuit;
        data.ArrayCopyOnWrite = profile.ArrayCopyOnWrite;
        if (!profile.CodeLocals) data.FORM.FUNC.CodeLocals = null;
        var memo = new Memo();
        data.BuiltinList = new LiveBuiltins(data, names, memo);   // after the version: the list depends on it
        var functions = new LiveGlobalFunctions(data, names, memo);
        data.GlobalFunctions = functions;
        Data = data;
        Context = new LiveGameContext(data, functions, names, profile, memo, assets);
    }

    /// <summary>A context whose names come from <paramref name="names"/>; <paramref name="assets"/>
    /// (optional) names asset ids for decompilation (ObjectDecompiler.cs).</summary>
    public static LiveContext Create(CodegenProfile profile, IRunnerNames names, IRunnerAssetNames assets = null) => new(profile, names, assets);

    /// <summary>Compiles against the live names. Misses are remembered only for this one compile.</summary>
    public GmlObject Compile(string name, string source)
    {
        Context.Memo.Clear();
        return ObjectCompiler.Compile(Data, name, source, Context);
    }
}

/// <summary>Per-compile memo of names the runner did not know (and of asset answers), so one compile
/// asks the runner once per identifier. Cleared before each compile: the runner's tables grow.</summary>
public sealed class Memo
{
    public readonly HashSet<string> NotBuiltin = new(), NotFunction = new();
    public readonly Dictionary<string, (bool Found, int Id)> Assets = new(), Scripts = new();
    public void Clear() { NotBuiltin.Clear(); NotFunction.Clear(); Assets.Clear(); Scripts.Clear(); }
}

/// <summary>UTMT's version-based built-in list (constants, variables, known functions), plus every
/// function the runner has. Found functions are added to <see cref="BuiltinList.Functions"/>, which
/// UTMT's code builder reads directly.</summary>
public sealed class LiveBuiltins : BuiltinList, IBuiltins
{
    readonly IRunnerNames _names;
    readonly Memo _memo;
    public LiveBuiltins(UndertaleData data, IRunnerNames names, Memo memo) : base(data) { _names = names; _memo = memo; }

    IBuiltinFunction IBuiltins.LookupBuiltinFunction(string name)
    {
        if (LookupBuiltinFunction(name) is IBuiltinFunction known) return known;
        if (_memo.NotBuiltin.Contains(name)) return null;
        if (!_names.IsBuiltinFunction(name)) { _memo.NotBuiltin.Add(name); return null; }
        var f = new FunctionInfo(name, 0, int.MaxValue);   // the runner checks the argument count itself
        Functions[name] = f;
        return f;
    }
}

/// <summary>Global functions (script functions) known to the runner: <c>foo</c> is one when the
/// runner has a script <c>gml_Script_foo</c> (GMLv2) or <c>foo</c> (older). Found ones are defined in
/// the base table, which UTMT's compile group reads and extends directly.</summary>
public sealed class LiveGlobalFunctions : GlobalFunctions, IGlobalFunctions
{
    readonly UndertaleData _data;
    readonly IRunnerNames _names;
    readonly Memo _memo;
    public LiveGlobalFunctions(UndertaleData data, IRunnerNames names, Memo memo) { _data = data; _names = names; _memo = memo; }

    bool IGlobalFunctions.FunctionNameExists(string name) => ((IGlobalFunctions)this).TryGetFunction(name, out _);

    bool IGlobalFunctions.TryGetFunction(string name, out IGMFunction function)
    {
        if (TryGetFunction(name, out function)) return true;
        if (_memo.NotFunction.Contains(name)) return false;
        string scriptName = "gml_Script_" + name;
        if (!_names.TryGetScript(scriptName, out _))
        {
            if (_data.IsVersionAtLeast(2, 3) || !_names.TryGetScript(name, out _)) { _memo.NotFunction.Add(name); return false; }
            scriptName = name;
        }
        var f = _data.Functions.EnsureDefined(scriptName, _data.Strings);
        DefineFunction(name, f);
        function = f;
        return true;
    }
}

/// <summary>Underanalyzer's game context with asset and script names from the runner. Re-implements
/// only the name lookups; everything version-dependent is UTMT's, driven by the profile.</summary>
public sealed class LiveGameContext : GlobalDecompileContext, IGameContext
{
    readonly IRunnerNames _names;
    readonly CodegenProfile _profile;
    readonly IRunnerAssetNames _assets;
    public Memo Memo { get; }

    public LiveGameContext(UndertaleData data, LiveGlobalFunctions functions, IRunnerNames names, CodegenProfile profile, Memo memo,
        IRunnerAssetNames assets = null)
        : base(data, functions)
    {
        _names = names; _profile = profile; Memo = memo; _assets = assets;
    }

    // Decompilation: asset ids used as values are named by the runner (the synthetic data has no
    // assets); audio groups are the profile's. Unknown ids stay numbers.
    string IGameContext.GetAssetName(AssetType assetType, int assetIndex)
    {
        if (assetIndex < 0) return null;
        if (assetType == AssetType.AudioGroup)
            return assetIndex < _profile.AudioGroups.Count ? _profile.AudioGroups[assetIndex] : null;
        return _assets?.AssetName(assetType, assetIndex) ?? GetAssetName(assetType, assetIndex);
    }

    int Encode(int index, RefType type) =>
        UsingAssetReferences ? (index & 0xffffff) | ((ConvertFromRefType(Data, type) & 0x7f) << 24) : index;

    bool IGameContext.GetAssetId(string assetName, out int assetId)
    {
        if (Memo.Assets.TryGetValue(assetName, out var hit)) { assetId = hit.Id; return hit.Found; }
        bool found = false;
        assetId = 0;
        if (_names.TryGetAsset(assetName, out int index, out int type) && index >= 0)
        {
            RefType? rt = null;
            try { rt = ConvertToRefType(Data, type); } catch (Exception) { }
            if (rt is RefType r && r != RefType.Script && r != RefType.RoomInstance) { assetId = Encode(index, r); found = true; }
        }
        if (!found)
        {
            // audio groups: compile-time constants without a runtime name lookup (profile)
            int g = _profile.AudioGroups.IndexOf(assetName);
            if (g >= 0) { assetId = Encode(g, RefType.Sound); found = true; }
        }
        Memo.Assets[assetName] = (found, assetId);
        return found;
    }

    bool IGameContext.GetScriptId(string scriptName, out int assetId)
    {
        if (Memo.Scripts.TryGetValue(scriptName, out var hit)) { assetId = hit.Id; return hit.Found; }
        bool found = _names.TryGetScript(scriptName, out int index) && index >= 0;
        assetId = found ? Encode(index, RefType.Script) : 0;
        Memo.Scripts[scriptName] = (found, assetId);
        return found;
    }

    bool IGameContext.GetScriptIdByFunctionName(string functionName, out int assetId) =>
        ((IGameContext)this).GetScriptId("gml_Script_" + functionName, out assetId);
}

/// <summary>
/// Stands in for a runner with the names of a prepared data.win (tests and the GmlObjectCompiler
/// --live mode): built-ins are UTMT's list plus the data.win's non-script functions and
/// <paramref name="extraBuiltins"/>; scripts and assets are the data.win's, at their data.win indices.
/// Compiling through it must give the same objects as compiling against the data.win itself.
/// </summary>
public sealed class DataWinNames : IRunnerNames
{
    readonly HashSet<string> _builtins = new();
    readonly Dictionary<string, int> _scripts = new();
    readonly Dictionary<string, (int, int)> _assets = new();

    public DataWinNames(UndertaleData data, IEnumerable<string> extraBuiltins = null)
    {
        var scriptNames = new HashSet<string>(data.Scripts.Where(s => s?.Name != null).Select(s => s.Name.Content));
        foreach (var f in data.Functions ?? (IList<UndertaleFunction>)Array.Empty<UndertaleFunction>())
            if (f?.Name?.Content is string n && !n.StartsWith("gml_Script_", StringComparison.Ordinal) && !scriptNames.Contains(n))
                _builtins.Add(n);
        if (data.BuiltinList != null) _builtins.UnionWith(data.BuiltinList.Functions.Keys);
        if (extraBuiltins != null) _builtins.UnionWith(extraBuiltins);
        for (int i = 0; i < data.Scripts.Count; i++)
            if (data.Scripts[i]?.Name?.Content is string n) _scripts[n] = i;
        void Add<T>(IList<T> list, RefType type) where T : UndertaleNamedResource
        {
            if (list == null) return;
            int t = ConvertFromRefType(data, type);
            for (int i = 0; i < list.Count; i++)
                if (list[i]?.Name?.Content is string n) _assets[n] = (i, t);
        }
        Add(data.GameObjects, RefType.Object); Add(data.Sprites, RefType.Sprite); Add(data.Sounds, RefType.Sound);
        Add(data.Backgrounds, RefType.Background); Add(data.Paths, RefType.Path); Add(data.Fonts, RefType.Font);
        Add(data.Timelines, RefType.Timeline); Add(data.Shaders, RefType.Shader); Add(data.Rooms, RefType.Room);
        Add(data.AnimationCurves, RefType.AnimCurve); Add(data.Sequences, RefType.Sequence); Add(data.ParticleSystems, RefType.ParticleSystem);
    }

    public bool IsBuiltinFunction(string name) => _builtins.Contains(name);
    public bool TryGetScript(string name, out int index) => _scripts.TryGetValue(name, out index);
    public bool TryGetAsset(string name, out int index, out int type)
    {
        bool ok = _assets.TryGetValue(name, out var a);
        (index, type) = ok ? a : (-1, -1);
        return ok;
    }
}
