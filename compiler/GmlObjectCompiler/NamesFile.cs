// A runner stand-in read from a text file, for the CLI and the tests: compile and decompile
// without a game and without a data.win (ROADMAP 68). One record per line:
//   builtin <name>                                         a built-in function
//   script <index> <name>                                  script table entry (gml_Script_foo / old-style foo)
//   asset <AssetType> <asset_get_type value> <index> <name> a non-script asset (AssetType: Underanalyzer's enum name)
// Lines starting with # are comments.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using Underanalyzer;

namespace GmlObjectCompiler;

public sealed class NamesFile : IRunnerNames, IRunnerAssetNames
{
    readonly HashSet<string> _builtins = new();
    readonly Dictionary<string, int> _scripts = new();
    readonly Dictionary<string, (int Index, int Type)> _assets = new();
    readonly Dictionary<(AssetType, int), string> _assetNames = new();

    public static NamesFile Load(string path) => Parse(File.ReadAllText(path));

    public static NamesFile Parse(string text)
    {
        var n = new NamesFile();
        int lineNo = 0;
        foreach (var raw in text.Replace("\r", "").Split('\n'))
        {
            lineNo++;
            var line = raw.Trim();
            if (line.Length == 0 || line[0] == '#') continue;
            var f = line.Split(' ', StringSplitOptions.RemoveEmptyEntries);
            static int I(string s) => int.Parse(s, CultureInfo.InvariantCulture);
            switch (f[0])
            {
                case "builtin" when f.Length == 2: n._builtins.Add(f[1]); break;
                case "script" when f.Length == 3: n._scripts[f[2]] = I(f[1]); break;
                case "asset" when f.Length == 5:
                    var type = Enum.Parse<AssetType>(f[1]);
                    n._assets[f[4]] = (I(f[3]), I(f[2]));
                    n._assetNames[(type, I(f[3]))] = f[4];
                    break;
                default: throw new InvalidDataException($"names file line {lineNo}: {line}");
            }
        }
        return n;
    }

    public bool IsBuiltinFunction(string name) => _builtins.Contains(name);
    public bool TryGetScript(string name, out int index) => _scripts.TryGetValue(name, out index);
    public bool TryGetAsset(string name, out int index, out int type)
    {
        bool ok = _assets.TryGetValue(name, out var a);
        (index, type) = ok ? a : (-1, -1);
        return ok;
    }
    public string AssetName(AssetType type, int index) => _assetNames.TryGetValue((type, index), out var s) ? s : null;
}
