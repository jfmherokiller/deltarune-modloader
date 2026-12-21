// In-process entry points for native hosts (hostfxr + hdt_get_function_pointer), used by the
// GmlRuntime (modloader/gml_runtime) and RunnerCompiler YYToolkit plugins. Same assembly as the CLI,
// so one shipped .NET runtime serves both.
// Two compile contexts: CompileObject compiles against a data.win loaded in-process (UndertaleModLib);
// SetLiveContext + CompileLive take every name from the running game through a native lookup
// callback and only the code generation profile from the data.win (cached; LiveContext.cs, ROADMAP 44).
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using GmlObjectCompiler;

namespace LooseModCompiler;

public static unsafe class RuntimeExports
{
    static UndertaleData loaded;
    static string loadedPath;

    static string Utf8(byte* p) => p == null ? null : Marshal.PtrToStringUTF8((IntPtr)p);

    static int Reply(string text, byte* output, int capacity)
    {
        var bytes = Encoding.UTF8.GetBytes(text);
        int n = Math.Min(bytes.Length, Math.Max(0, capacity - 1));
        if (output != null && capacity > 0) { Marshal.Copy(bytes, 0, (IntPtr)output, n); output[n] = 0; }
        return bytes.Length;
    }

    /// <summary>Liveness check: runtime version and process id, proving the CLR runs in the host.</summary>
    [UnmanagedCallersOnly]
    public static int Ping(byte* output, int capacity) =>
        Reply($"LooseModCompiler runtime {Environment.Version} in pid {Environment.ProcessId}, {RuntimeInformation.OSDescription}", output, capacity);

    static readonly object compileLock = new();
    static UndertaleData objectContext;
    static string objectContextPath;
    static bool objectContextYyc;

    /// <summary>
    /// Compile <paramref name="gml"/> as code entry <paramref name="codeName"/> into a linkable object
    /// (.gmlo text, compiler/RUNTIME_COMPILER.md) for gmlo::Linker / gmlrt::Runtime. The data.win at
    /// <paramref name="dataPath"/> is only the compile context (VM or YYC; loaded once, prepared with
    /// ObjectCompiler.PrepareContext). Thread-safe. Empty <paramref name="gml"/> only loads the context.
    /// Returns the text length in bytes, or -(error length) - 1 with the error in the output.
    /// </summary>
    [UnmanagedCallersOnly]
    public static int CompileObject(byte* dataPath, byte* codeName, byte* gml, byte* output, int capacity)
    {
        try
        {
            var path = Utf8(dataPath); var name = Utf8(codeName); var source = Utf8(gml) ?? "";
            lock (compileLock)
            {
                if (objectContext == null || objectContextPath != path)
                {
                    using var fs = File.OpenRead(path);
                    objectContext = UndertaleIO.Read(fs, (_, _) => { }, _ => { });
                    objectContextPath = path;
                    objectContextYyc = objectContext.IsYYC();   // before PrepareContext adds CODE
                    GmlObjectCompiler.ObjectCompiler.PrepareContext(objectContext);
                }
                if (source.Length == 0) return Reply(objectContextYyc ? "context YYC" : "context VM", output, capacity);
                var obj = GmlObjectCompiler.ObjectCompiler.Compile(objectContext, name, source);
                return Reply(obj.ToText(), output, capacity);
            }
        }
        catch (Exception e)
        {
            return -Reply(e.Message, output, capacity) - 1;
        }
    }

    // ---- live compile context (ROADMAP 44) ----------------------------------------------------

    /// <summary>
    /// Runner name lookups through the host's callback <c>int lookup(int kind, const char* name, int* out)</c>:
    /// kind 0 = built-in function (returns 1/0), 1 = script by script-table name (out[0] = index),
    /// 2 = non-script asset (out[0] = index, out[1] = asset_get_type value). A negative return means
    /// the host cannot answer now (asset lookups off the game thread); the compile fails with that.
    /// </summary>
    sealed class NativeRunnerNames : IRunnerNames
    {
        readonly delegate* unmanaged<int, byte*, int*, int> _lookup;
        public NativeRunnerNames(delegate* unmanaged<int, byte*, int*, int> lookup) => _lookup = lookup;

        int Ask(int kind, string name, int* result)
        {
            int n = Encoding.UTF8.GetByteCount(name);
            byte* buf = stackalloc byte[n + 1];
            Encoding.UTF8.GetBytes(name, new Span<byte>(buf, n));
            buf[n] = 0;
            int r = _lookup(kind, buf, result);
            if (r < 0)
                throw new InvalidOperationException(kind == 2
                    ? $"cannot look up \"{name}\" here: asset names resolve on the game thread only (compile from a YYTK callback)"
                    : $"runner lookup of \"{name}\" failed ({r})");
            return r;
        }

        public bool IsBuiltinFunction(string name) { int* o = stackalloc int[2]; return Ask(0, name, o) > 0; }
        public bool TryGetScript(string name, out int index) { int* o = stackalloc int[2]; o[0] = -1; bool ok = Ask(1, name, o) > 0; index = o[0]; return ok; }
        public bool TryGetAsset(string name, out int index, out int type)
        {
            int* o = stackalloc int[2]; o[0] = -1; o[1] = -1;
            bool ok = Ask(2, name, o) > 0;
            index = o[0]; type = o[1];
            return ok;
        }
    }

    static LiveContext liveContext;
    static NativeRunnerNames liveNames;

    /// <summary>Asset names through the host's callback <c>int name(int assetType, int index, char* out, int capacity)</c>
    /// (assetType: Underanalyzer's AssetType): the name's length, or a negative value for none.</summary>
    sealed class NativeAssetNames : IRunnerAssetNames
    {
        readonly delegate* unmanaged<int, int, byte*, int, int> _name;
        public NativeAssetNames(delegate* unmanaged<int, int, byte*, int, int> name) => _name = name;
        public string AssetName(Underanalyzer.AssetType type, int index)
        {
            if (_name == null) return null;
            byte* buf = stackalloc byte[256];
            int n = _name((int)type, index, buf, 256);
            return n > 0 && n < 256 ? Encoding.UTF8.GetString(buf, n) : null;
        }
    }

    /// <summary>
    /// Decompiles a linkable object unlinked from the running game (ROADMAP 68: modloader/include/
    /// gmlo_unlink.hpp makes it from the VM's live bytecode) into GML, against the live context's
    /// code generation profile and names (<see cref="SetLiveContext"/>). <paramref name="assetName"/>
    /// names asset ids (may be null: they stay numbers). There is no data.win fallback: without the
    /// live context this fails. Runs the host's callbacks on the calling thread (the game thread).
    /// Returns the GML length in bytes, or -(error length) - 1.
    /// </summary>
    [UnmanagedCallersOnly]
    public static int DecompileLive(byte* gmloText, delegate* unmanaged<int, int, byte*, int, int> assetName, byte* output, int capacity)
    {
        try
        {
            var text = Utf8(gmloText) ?? "";
            lock (compileLock)
            {
                if (liveContext == null || liveNames == null)
                    throw new InvalidOperationException("no live compile context: live decompilation needs the runner's names (SetLiveContext); it never reads a data.win");
                var obj = GmlObject.Parse(text);
                return Reply(ObjectDecompiler.Decompile(liveContext.Profile, liveNames, new NativeAssetNames(assetName), obj), output, capacity);
            }
        }
        catch (Exception e)
        {
            return -Reply(e.GetType().Name + ": " + e.Message, output, capacity) - 1;
        }
    }

    /// <summary>
    /// Sets up the live compile context: names from <paramref name="lookup"/> (see NativeRunnerNames),
    /// the code generation profile from <paramref name="cachePath"/> or, when that is missing or was
    /// made from another data.win, from <paramref name="dataPath"/> (then cached). Call again to
    /// replace it. Returns the description length, or -(error length) - 1.
    /// </summary>
    [UnmanagedCallersOnly]
    public static int SetLiveContext(byte* dataPath, byte* cachePath, delegate* unmanaged<int, byte*, int*, int> lookup, byte* output, int capacity)
    {
        try
        {
            if (lookup == null) throw new ArgumentNullException(nameof(lookup));
            var clock = Stopwatch.StartNew();
            lock (compileLock)
            {
                var profile = CodegenProfile.Load(Utf8(dataPath), Utf8(cachePath), out string how);
                liveNames = new NativeRunnerNames(lookup);
                liveContext = LiveContext.Create(profile, liveNames);
                return Reply($"context live {(profile.Yyc ? "YYC" : "VM")}, GMS {profile.Version}, bytecode {profile.Bytecode}, profile {how} in {clock.ElapsedMilliseconds} ms",
                    output, capacity);
            }
        }
        catch (Exception e)
        {
            return -Reply(e.Message, output, capacity) - 1;
        }
    }

    /// <summary>
    /// <see cref="CompileObject"/> against the live context (<see cref="SetLiveContext"/>). Runs the
    /// host's lookup callback on the calling thread. Returns the .gmlo text length, or -(error length) - 1.
    /// </summary>
    [UnmanagedCallersOnly]
    public static int CompileLive(byte* codeName, byte* gml, byte* output, int capacity)
    {
        try
        {
            var name = Utf8(codeName); var source = Utf8(gml) ?? "";
            lock (compileLock)
            {
                if (liveContext == null) throw new InvalidOperationException("no live compile context (SetLiveContext)");
                return Reply(liveContext.Compile(name, source).ToText(), output, capacity);
            }
        }
        catch (Exception e)
        {
            return -Reply(e.Message, output, capacity) - 1;
        }
    }

    /// <summary>
    /// Compile <paramref name="gml"/> as code entry <paramref name="codeName"/> against data.win at
    /// <paramref name="dataPath"/> (loaded once and cached) and return a disassembly report.
    /// Returns the report length in bytes, or -1 on failure (report holds the error).
    /// </summary>
    [UnmanagedCallersOnly]
    public static int Compile(byte* dataPath, byte* codeName, byte* gml, byte* output, int capacity)
    {
        try
        {
            var path = Utf8(dataPath); var name = Utf8(codeName); var source = Utf8(gml);
            var report = new StringBuilder();
            var clock = Stopwatch.StartNew();
            if (loaded == null || loadedPath != path)
            {
                using var fs = File.OpenRead(path);
                loaded = UndertaleIO.Read(fs, (_, _) => { }, _ => { });
                loadedPath = path;
                report.Append($"loaded {path} in {clock.ElapsedMilliseconds} ms; ");
                clock.Restart();
            }
            GmlObjectCompiler.ObjectCompiler.DefineModloaderBuiltins(loaded);
            var group = new CodeImportGroup(loaded) { AutoCreateAssets = false };
            group.QueueReplace(name, source);
            var result = group.Import(false);
            if (!result.Successful) return -Math.Abs(Reply("compile failed: " + result.PrintAllErrors(false), output, capacity)) - 1;
            var code = loaded.Code.ByName(name);
            report.Append($"compiled {name} in {clock.ElapsedMilliseconds} ms: {code.Instructions.Count} instructions, {code.Length} bytes\n");
            report.Append(code.Disassemble(loaded.Variables, loaded.CodeLocals?.For(code), loaded.CodeLocals == null));
            return Reply(report.ToString(), output, capacity);
        }
        catch (Exception e)
        {
            Reply(e.ToString(), output, capacity);
            return -1;
        }
    }
}
