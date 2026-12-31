// ImportLooseMod.csx - non-interactive loose-asset import for UndertaleModCli.
// Run by the DELTARUNE modloader when the game reads a data.win (see modloader/README.md).
//
// env DR_MOD_DIRS = ';'-separated mod roots for this data.win, in load order (later wins),
//                   e.g. mods\CheatMenu\chapter2_windows;mods\Other\chapter2_windows
// env DR_OUT_PIPE = named pipe to stream the patched data.win to (optional; if unset the
//                   CLI's own -o option can be used for testing)
//
// Inside each mod root:
//   sprites\<sprite_name>_<frame>.png   replace a frame / add frames / create a new sprite
//   sprites\<sprite_name>.origin.txt    optional "x y" origin for NEW sprites (default 0 0)
//   sounds\<sound_name>.ogg|.wav        replace an existing sound or add a new one
//                                       (embedded into data.win, default audio group).
//                                       Also replaces streamed SOND entries (flags without
//                                       IsEmbedded: the <name>.ogg next to data.win); the
//                                       replacement is embedded, the file on disk is untouched.
//                                       Streamed music in mus\ has no SOND entry: LooseMods
//                                       redirects it at run time (mods\<Mod>\mus\<file>.ogg).
//   code\<gml_CodeName>.gml             replace / create code (UTMT naming)
// Sprites and sounds are imported first so GML can reference new asset names.
// Order is deterministic: roots in DR_MOD_DIRS order (the loader's load order: load_order.txt,
// then alphabetical; all_chapters before the chapter folder), files inside a root sorted by
// name (ordinal, case-insensitive). Later roots win full replacements; patches stack in order.
// Failures stay inside one mod: a mod with a full .gml that does not compile is left out as a whole
// and the import starts over without it (see "full replacements"); a sprite whose PNG can't be
// used, and a patch that does not apply, are skipped on their own. Each one is logged.
using System;
using System.IO;
using System.Linq;
using System.Collections;
using System.Collections.Generic;
using System.Text.RegularExpressions;
using UndertaleModLib.Util;
using ImageMagick;

EnsureDataLoaded();

string dirsEnv = Environment.GetEnvironmentVariable("DR_MOD_DIRS")
              ?? Environment.GetEnvironmentVariable("DR_GML_DIRS");   // old name: code dirs only
if (string.IsNullOrEmpty(dirsEnv))
    throw new ScriptException("DR_MOD_DIRS is not set");
var roots = dirsEnv.Split(';', StringSplitOptions.RemoveEmptyEntries)
                   .Select(d => Path.GetFileName(d.TrimEnd('\\', '/')).Equals("code", StringComparison.OrdinalIgnoreCase)
                                ? Path.GetDirectoryName(d.TrimEnd('\\', '/')) : d)
                   .Where(Directory.Exists).ToList();

// ---------------------------------------------------------------- collect (later mod wins)
var frameRx = new Regex(@"^(.+?)_(\d+)$");
var spriteFrames = new Dictionary<string, SortedDictionary<int, string>>(StringComparer.Ordinal);
var spriteOrigins = new Dictionary<string, (int, int)>(StringComparer.Ordinal);
var sounds = new Dictionary<string, string>(StringComparer.Ordinal);
var soundProviders = new Dictionary<string, List<string>>(StringComparer.Ordinal);   // name -> files, load order
var gml = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
var gmlRoots = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);   // code entry -> mod root of its file
var patchFiles = new List<string>();
foreach (string root in roots)
{
    string sd = Path.Combine(root, "sprites");
    if (Directory.Exists(sd))
    {
        foreach (string f in Directory.GetFiles(sd, "*.png", SearchOption.AllDirectories).OrderBy(x => x, StringComparer.OrdinalIgnoreCase))
        {
            var m = frameRx.Match(Path.GetFileNameWithoutExtension(f));
            if (!m.Success || !int.TryParse(m.Groups[2].Value, out int frameNo)) { Console.WriteLine($"[DR] WARN sprite file without _<frame>: {f} (skipped)"); continue; }
            if (!spriteFrames.TryGetValue(m.Groups[1].Value, out var frames))
                spriteFrames[m.Groups[1].Value] = frames = new SortedDictionary<int, string>();
            frames[frameNo] = f;
        }
        foreach (string f in Directory.GetFiles(sd, "*.origin.txt", SearchOption.AllDirectories).OrderBy(x => x, StringComparer.OrdinalIgnoreCase))
        {
            var p = File.ReadAllText(f).Split(new[] { ' ', ',', '\t', '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries);
            if (p.Length >= 2 && int.TryParse(p[0], out int originX) && int.TryParse(p[1], out int originY))
                spriteOrigins[Path.GetFileName(f)[..^".origin.txt".Length]] = (originX, originY);
            else Console.WriteLine($"[DR] WARN {f} is not \"x y\" (two whole numbers); ignored");
        }
    }
    string snd = Path.Combine(root, "sounds");
    if (Directory.Exists(snd))
        foreach (string f in Directory.GetFiles(snd).OrderBy(x => x, StringComparer.OrdinalIgnoreCase))
            if (f.EndsWith(".ogg", StringComparison.OrdinalIgnoreCase) || f.EndsWith(".wav", StringComparison.OrdinalIgnoreCase))
            {
                string sn = Path.GetFileNameWithoutExtension(f);
                sounds[sn] = f;                                      // later mod wins
                if (!soundProviders.TryGetValue(sn, out var prov)) soundProviders[sn] = prov = new List<string>();
                prov.Add(f);
            }
    string cd = Path.Combine(root, "code");
    if (Directory.Exists(cd))
        foreach (string f in Directory.GetFiles(cd).OrderBy(x => x, StringComparer.OrdinalIgnoreCase))
        {
            string fn = Path.GetFileName(f);
            if (fn.EndsWith(".append.gml", StringComparison.OrdinalIgnoreCase) ||
                fn.EndsWith(".prepend.gml", StringComparison.OrdinalIgnoreCase) ||
                fn.EndsWith(".patch", StringComparison.OrdinalIgnoreCase) ||
                fn.EndsWith(".diff", StringComparison.OrdinalIgnoreCase))
                patchFiles.Add(f);                                   // applied in mod order
            else if (fn.EndsWith(".gml", StringComparison.OrdinalIgnoreCase))
            {
                gml[Path.GetFileNameWithoutExtension(f)] = f;        // later mod wins
                gmlRoots[Path.GetFileNameWithoutExtension(f)] = root;
            }
        }
}
Console.WriteLine($"[DR] {roots.Count} mod root(s): {spriteFrames.Count} sprite(s), {sounds.Count} sound(s), {gml.Count} GML file(s), {patchFiles.Count} patch file(s)");

// ---------------------------------------------------------------- sprite checks (before anything is changed)
foreach (string root in roots)
    foreach (string d in Directory.GetDirectories(root))
    {
        string dn = Path.GetFileName(d);
        if (dn.Equals("sprites", StringComparison.OrdinalIgnoreCase) || dn.Equals("code", StringComparison.OrdinalIgnoreCase)
            || dn.Equals("sounds", StringComparison.OrdinalIgnoreCase)) continue;
        if (Directory.EnumerateFiles(d, "*.png", SearchOption.AllDirectories).Any())
            Console.WriteLine($"[DR] WARN {d} is ignored; sprite PNGs go in {Path.Combine(root, "sprites")}");
    }
foreach (string name in spriteFrames.Keys.ToList())
{
    var frames = spriteFrames[name];
    string from = ModOf(frames.Values.First());
    var van = Data.Sprites.ByName(name);
    if (van is null)
    {
        var near = NearestSprite(name);
        if (near != null && !spriteOrigins.ContainsKey(name))
            Console.WriteLine($"[DR] WARN {name} ({from}) is not a sprite in this chapter - did you mean {near}? " +
                              $"It will be added as a NEW sprite that nothing draws. If that's intended, add {name}.origin.txt to silence this.");
        int expect = 0;
        foreach (int f in frames.Keys)
        {
            if (f != expect)
            {
                Console.WriteLine($"[DR] ERROR new sprite {name} ({from}): frame {expect} is missing (frames must be _0, _1, _2 ... without gaps); sprite skipped");
                spriteFrames.Remove(name);
                break;
            }
            expect++;
        }
        continue;
    }
    int vanCount = van.Textures.Count;
    var extra = frames.Keys.Where(f => f >= vanCount).ToList();
    if (extra.Count > 0)
    {
        int hole = Enumerable.Range(vanCount, extra.Max() - vanCount + 1).FirstOrDefault(f => !frames.ContainsKey(f), -1);
        if (hole >= 0)
        {
            Console.WriteLine($"[DR] ERROR {name} ({from}): has {vanCount} frame(s) (_0.._{vanCount - 1}); added frames must continue from _{vanCount}, but _{hole} is missing; sprite skipped");
            spriteFrames.Remove(name);
            continue;
        }
        Console.WriteLine($"[DR] WARN {name} ({from}): adds frame(s) _{extra.Min()}.._{extra.Max()} beyond the original {vanCount}; the game's code may never show them");
    }
    foreach (var (f, path) in frames)
    {
        var (w, h) = PngSize(path);
        if (w != van.Width || h != van.Height)
            Console.WriteLine($"[DR] WARN {name}_{f} ({from}) is {w}x{h} but the original is {van.Width}x{van.Height}; " +
                              $"it is drawn from origin {van.OriginX},{van.OriginY} (top-left based), so it may look shifted");
    }
    var replaced = frames.Keys.Where(f => f < vanCount).ToList();
    if (replaced.Count > 0)
        Console.WriteLine($"[DR] sprite {name}: replacing frame(s) {Ranges(replaced)} of {vanCount} ({from})" +
                          (replaced.Count < vanCount ? $"; frames {Ranges(Enumerable.Range(0, vanCount).Except(replaced).ToList())} stay original" : ""));
}

string ModOf(string path)
{
    // mods\<Mod>\<chapter|all_chapters>\sprites|sounds\... -> <Mod>; launcher: mods\<Mod>\sounds\...
    var parts = Path.GetFullPath(path).Split(Path.DirectorySeparatorChar);
    int i = Array.FindLastIndex(parts, p => p.Equals("sprites", StringComparison.OrdinalIgnoreCase)
                                         || p.Equals("sounds", StringComparison.OrdinalIgnoreCase));
    if (i >= 2 && parts[i - 2].Equals("mods", StringComparison.OrdinalIgnoreCase)) return parts[i - 1];
    return i >= 2 ? parts[i - 2] : path;
}
// mods\<Mod>\<chapter|all_chapters> -> <Mod>; launcher root: mods\<Mod> (or mods\<Mod>\.) -> <Mod>
string ModOfRoot(string root)
{
    var dir = new DirectoryInfo(Path.TrimEndingDirectorySeparator(Path.GetFullPath(root)));
    return dir.Parent is null || dir.Parent.Name.Equals("mods", StringComparison.OrdinalIgnoreCase) ? dir.Name : dir.Parent.Name;
}
string NearestSprite(string name)
{
    string best = null; int bd = int.MaxValue;
    string lo = name.ToLowerInvariant();
    foreach (var s in Data.Sprites)
    {
        if (s?.Name is null) continue;
        int d = Lev(lo, s.Name.Content.ToLowerInvariant(), bd);
        if (d < bd) { bd = d; best = s.Name.Content; }
    }
    return bd <= Math.Max(2, name.Length / 5) ? best : null;
}
static int Lev(string a, string b, int cap)
{
    if (Math.Abs(a.Length - b.Length) >= cap) return cap;
    var prev = new int[b.Length + 1]; var cur = new int[b.Length + 1];
    for (int j = 0; j <= b.Length; j++) prev[j] = j;
    for (int i = 1; i <= a.Length; i++)
    {
        cur[0] = i; int rowMin = cur[0];
        for (int j = 1; j <= b.Length; j++)
        {
            cur[j] = Math.Min(Math.Min(prev[j] + 1, cur[j - 1] + 1), prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1));
            rowMin = Math.Min(rowMin, cur[j]);
        }
        if (rowMin >= cap) return cap;
        (prev, cur) = (cur, prev);
    }
    return prev[b.Length];
}
// ImageMagick stamps date:create/modify/timestamp tEXt chunks (and tIME) into every PNG it
// encodes. Drop them so the same mods always produce the same data.win bytes.
static byte[] StripPngTimestamps(ReadOnlySpan<byte> png)
{
    var output = new List<byte>(png.Length);
    output.AddRange(png.Slice(0, 8).ToArray());
    for (int at = 8; at + 12 <= png.Length;)
    {
        int length = (png[at] << 24) | (png[at + 1] << 16) | (png[at + 2] << 8) | png[at + 3];
        if (length < 0 || at + 12 + length > png.Length) { output.AddRange(png.Slice(at).ToArray()); break; }
        string type = System.Text.Encoding.ASCII.GetString(png.Slice(at + 4, 4));
        var data = png.Slice(at + 8, length);
        bool timestamp = type == "tIME" ||
            (type == "tEXt" && System.Text.Encoding.Latin1.GetString(data).StartsWith("date:"));
        if (!timestamp) output.AddRange(png.Slice(at, 12 + length).ToArray());
        at += 12 + length;
    }
    return output.ToArray();
}

static (uint, uint) PngSize(string path)
{
    using var fs = File.OpenRead(path);
    var hdr = new byte[24];
    if (fs.Read(hdr, 0, 24) == 24 && hdr[1] == 'P' && hdr[2] == 'N' && hdr[3] == 'G')
        return ((uint)(hdr[16] << 24 | hdr[17] << 16 | hdr[18] << 8 | hdr[19]), (uint)(hdr[20] << 24 | hdr[21] << 16 | hdr[22] << 8 | hdr[23]));
    return (0, 0);
}
static string Ranges(List<int> xs)
{
    var s = new List<string>(); xs.Sort();
    for (int i = 0; i < xs.Count; )
    {
        int j = i; while (j + 1 < xs.Count && xs[j + 1] == xs[j] + 1) j++;
        s.Add(i == j ? $"_{xs[i]}" : $"_{xs[i]}.._{xs[j]}"); i = j + 1;
    }
    return string.Join(", ", s);
}

// ---------------------------------------------------------------- sprites
if (spriteFrames.Count > 0)
    ImportSprites();

void ImportSprites()
{
    const int PAGE = 2048, PAD = 2;
    var images = new List<(string sprite, int frame, MagickImage img)>();
    try
    {
        foreach (var (name, frames) in spriteFrames.OrderBy(k => k.Key, StringComparer.Ordinal).ToList())
        {
            // An unusable PNG skips its whole sprite: dropping one frame could leave a hole.
            int firstImage = images.Count;
            string problem = null;
            foreach (var (frame, path) in frames)
            {
                try
                {
                    var img = new MagickImage(path);
                    images.Add((name, frame, img));
                    img.Format = MagickFormat.Png32;
                    if (img.Width > PAGE || img.Height > PAGE) problem = $"{path} is {img.Width}x{img.Height}, larger than {PAGE}x{PAGE}";
                }
                catch (Exception e) { problem = $"can't read {path} ({e.GetType().Name}: {e.Message})"; }
                if (problem != null) break;
            }
            if (problem is null) continue;
            for (int i = firstImage; i < images.Count; i++) images[i].img.Dispose();
            images.RemoveRange(firstImage, images.Count - firstImage);
            spriteFrames.Remove(name);
            Console.WriteLine($"[DR] ERROR sprite {name}: {problem}; sprite skipped");
        }

        // simple shelf packer, 2 px padding, pages up to 2048x2048
        var order = images.OrderByDescending(i => i.img.Height).ThenByDescending(i => i.img.Width)
                          .ThenBy(i => i.sprite, StringComparer.Ordinal).ThenBy(i => i.frame).ToList();
        var pages = new List<List<(int x, int y, (string sprite, int frame, MagickImage img) item)>>();
        var cur = new List<(int, int, (string, int, MagickImage))>();
        int cx = 0, cy = 0, rowH = 0;
        foreach (var it in order)
        {
            int w = (int)it.img.Width, h = (int)it.img.Height;
            if (cx + w > PAGE) { cx = 0; cy += rowH + PAD; rowH = 0; }
            if (cy + h > PAGE) { pages.Add(cur); cur = new(); cx = 0; cy = 0; rowH = 0; }
            cur.Add((cx, cy, it));
            cx += w + PAD; rowH = Math.Max(rowH, h);
        }
        if (cur.Count > 0) pages.Add(cur);

        bool noMasksForBasicRectangles = Data.IsVersionAtLeast(2022, 9);
        foreach (var page in pages)
        {
            int pw = 1, ph = 1;
            foreach (var (x, y, it) in page) { pw = Math.Max(pw, x + (int)it.img.Width); ph = Math.Max(ph, y + (int)it.img.Height); }
            using var atlas = new MagickImage(MagickColors.Transparent, (uint)pw, (uint)ph);
            foreach (var (x, y, it) in page)
                atlas.Composite(it.img, x, y, CompositeOperator.Copy);

            var tex = new UndertaleEmbeddedTexture();
            tex.Name = new UndertaleString($"Texture {Data.EmbeddedTextures.Count}");
            tex.TextureData.Image = GMImage.FromPng(StripPngTimestamps(GMImage.FromMagickImage(atlas).ConvertToPng().ToSpan()));
            Data.EmbeddedTextures.Add(tex);

            foreach (var (x, y, it) in page)
            {
                int w = (int)it.img.Width, h = (int)it.img.Height;
                var tpi = new UndertaleTexturePageItem
                {
                    Name = new UndertaleString($"PageItem {Data.TexturePageItems.Count}"),
                    SourceX = (ushort)x, SourceY = (ushort)y, SourceWidth = (ushort)w, SourceHeight = (ushort)h,
                    TargetX = 0, TargetY = 0, TargetWidth = (ushort)w, TargetHeight = (ushort)h,
                    BoundingWidth = (ushort)w, BoundingHeight = (ushort)h,
                    TexturePage = tex
                };
                Data.TexturePageItems.Add(tpi);
                var entry = new UndertaleSprite.TextureEntry { Texture = tpi };

                var spr = Data.Sprites.ByName(it.sprite);
                bool isNew = spr is null;
                if (isNew)
                {
                    spr = new UndertaleSprite { Name = Data.Strings.MakeString(it.sprite) };
                    spr.Width = (uint)w; spr.Height = (uint)h;
                    spr.MarginLeft = 0; spr.MarginTop = 0; spr.MarginRight = w - 1; spr.MarginBottom = h - 1;
                    if (spriteOrigins.TryGetValue(it.sprite, out var o)) { spr.OriginX = o.Item1; spr.OriginY = o.Item2; }
                    Data.Sprites.Add(spr);
                    Console.WriteLine($"[DR] new sprite {it.sprite} ({w}x{h})");
                }
                while (spr.Textures.Count <= it.frame) spr.Textures.Add(null);
                spr.Textures[it.frame] = entry;

                if (it.frame == 0 && (w != spr.Width || h != spr.Height))
                {
                    Console.WriteLine($"[DR] sprite {it.sprite} resized {spr.Width}x{spr.Height} -> {w}x{h}");
                    spr.Width = (uint)w; spr.Height = (uint)h;
                    if (spr.BBoxMode != 2) { spr.MarginLeft = 0; spr.MarginTop = 0; spr.MarginRight = w - 1; spr.MarginBottom = h - 1; }
                }

                // collision mask from frame 0 (only where the runner needs one)
                bool needMask = it.frame == 0 && (isNew
                    ? !noMasksForBasicRectangles
                    : spr.CollisionMasks.Count > 0);
                if (needMask)
                {
                    spr.CollisionMasks.Clear();
                    spr.CollisionMasks.Add(spr.NewMaskEntry(Data));
                    var (mw, mh) = spr.CalculateMaskDimensions(Data);
                    int stride = ((mw + 7) / 8) * 8;
                    var bits = new BitArray(stride * mh);
                    var px = it.img.GetPixels();
                    for (int yy = 0; yy < mh && yy < h; yy++)
                        for (int xx = 0; xx < mw && xx < w; xx++)
                            bits[yy * stride + xx] = px.GetPixel(xx, yy).ToColor().A > 0;
                    var rev = new BitArray(bits.Length);
                    for (int i = 0; i < bits.Length; i += 8)
                        for (int j = 0; j < 8; j++)
                            rev[j + i] = bits[-(j - 7) + i];
                    var bytes = new byte[bits.Length / 8];
                    rev.CopyTo(bytes, 0);
                    Array.Copy(bytes, spr.CollisionMasks[0].Data, Math.Min(bytes.Length, spr.CollisionMasks[0].Data.Length));
                }
            }
        }
        foreach (var (name, frames) in spriteFrames)
        {
            var spr = Data.Sprites.ByName(name);
            int holes = spr.Textures.Count(t => t is null);
            if (holes > 0) Console.WriteLine($"[DR] ERROR sprite {name} still has {holes} empty frame(s)");
        }
        Console.WriteLine($"[DR] sprites OK ({images.Count} frame(s) on {pages.Count} new texture page(s))");
    }
    finally
    {
        foreach (var i in images) i.img.Dispose();
    }
}

// ---------------------------------------------------------------- sounds
// Every applied override is logged with its mod and file; several mods on one name resolve by
// load order (the last one wins, like full .gml replacements) and the conflict is logged. A file
// that can't be read or isn't Ogg/RIFF data is skipped with a WARN instead of failing the build.
foreach (var (name, prov) in soundProviders.OrderBy(k => k.Key, StringComparer.Ordinal))
    if (prov.Select(ModOf).Distinct(StringComparer.OrdinalIgnoreCase).Count() > 1)
        Console.WriteLine($"[DR] sound {name}: provided by {string.Join(", ", prov.Select(ModOf))}; " +
                          $"{ModOf(prov[^1])} wins (load order)");
int soundsDone = 0;
if (sounds.Count > 0)
{
    int builtin = Data.GetBuiltinSoundGroupID();
    var builtinGroup = Data.AudioGroups.Count > 0 ? Data.AudioGroups[builtin] : null;
    foreach (var (name, path) in sounds.OrderBy(k => k.Key, StringComparer.Ordinal))
    {
        string from = ModOf(path);
        bool isOgg = path.EndsWith(".ogg", StringComparison.OrdinalIgnoreCase);
        byte[] bytes;
        try { bytes = File.ReadAllBytes(path); }
        catch (Exception e)
        {
            Console.WriteLine($"[DR] WARN sound {name} ({from}): can't read {path} ({e.GetType().Name}: {e.Message}); skipped");
            continue;
        }
        string magic = bytes.Length >= 4 ? System.Text.Encoding.ASCII.GetString(bytes, 0, 4) : "";
        if (magic != (isOgg ? "OggS" : "RIFF"))
        {
            Console.WriteLine($"[DR] WARN sound {name} ({from}): {path} is not {(isOgg ? "an Ogg Vorbis" : "a RIFF WAVE")} file " +
                              $"({bytes.Length} bytes); skipped");
            continue;
        }
        var snd = Data.Sounds.ByName(name);
        string was;
        if (snd is null)
        {
            var near = NearestSound(name);
            if (near != null)
                Console.WriteLine($"[DR] WARN {name} ({from}) is not a sound in this data.win - did you mean {near}? " +
                                  "It is added as a NEW sound that only your own code plays.");
            snd = new UndertaleSound
            {
                Name = Data.Strings.MakeString(name),
                Volume = 1.0f, Pitch = 1.0f, Effects = 0,
            };
            Data.Sounds.Add(snd);
            was = "new sound";
        }
        else if (!snd.Flags.HasFlag(UndertaleSound.AudioEntryFlags.IsEmbedded) &&
                 !snd.Flags.HasFlag(UndertaleSound.AudioEntryFlags.IsCompressed))
            was = $"streamed sound (was {snd.File?.Content} next to data.win; now embedded, the file is untouched)";
        else
            was = snd.GroupID != builtin ? $"embedded sound (audio group {snd.GroupID}, moved to the default group)" : "embedded sound";
        var audio = new UndertaleEmbeddedAudio { Data = bytes };
        Data.EmbeddedAudio.Add(audio);
        var flags = isOgg ? UndertaleSound.AudioEntryFlags.IsCompressed | UndertaleSound.AudioEntryFlags.Regular
                          : UndertaleSound.AudioEntryFlags.IsEmbedded | UndertaleSound.AudioEntryFlags.Regular;
        snd.Flags = flags;
        snd.Type = Data.Strings.MakeString(isOgg ? ".ogg" : ".wav");
        snd.File = Data.Strings.MakeString(Path.GetFileName(path));
        snd.AudioFile = audio;
        snd.AudioGroup = builtinGroup;
        snd.GroupID = builtin;
        soundsDone++;
        Console.WriteLine($"[DR] sound {name} ({from}): {was} <- {path}");
    }
    Console.WriteLine($"[DR] sounds OK ({soundsDone} of {sounds.Count})");
}
string NearestSound(string name)
{
    string best = null; int bd = int.MaxValue;
    string lo = name.ToLowerInvariant();
    foreach (var s in Data.Sounds)
    {
        if (s?.Name is null) continue;
        int d = Lev(lo, s.Name.Content.ToLowerInvariant(), bd);
        if (d < bd) { bd = d; best = s.Name.Content; }
    }
    return bd <= Math.Max(2, name.Length / 5) ? best : null;
}

// ---------------------------------------------------------------- code: ModHost built-ins
// modloader_config_path / modloader_data_dir / modloader_log_dir (docs/mod_storage.md) are
// registered by ModHost at run time; declared here so calls compile to call.i. Only
// LooseModCompiler has the list (GmlObject.cs); under UndertaleModCli they stay unknown names.
#if DR_LOOSEMODCOMPILER
GmlObjectCompiler.ObjectCompiler.DefineModloaderBuiltins(Data);
#endif

// ---------------------------------------------------------------- code: full replacements
// All files compile as one batch, so they can call each other. When that fails, each file is tried
// alone to find the broken ones, and the import starts over without the mods they belong to. The
// whole mod goes, not just the file: the rest of it would call code that isn't there and fail in
// the middle of the game. Starting over in a new process gives a clean Data (the trial compiles
// and the mod's sprites and sounds are already in this one) and lets an earlier mod's version of
// the same entry win again.
if (gml.Count > 0)
{
    string codeError = ImportCode(gml.Keys);
    if (codeError != null)
    {
        Console.WriteLine($"[DR] WARN GML import failed, looking for the mod(s) that cause it:\n{codeError}");
        var brokenMods = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (string entry in gml.Keys.OrderBy(k => k, StringComparer.Ordinal))
        {
            string entryError = ImportCode(new[] { entry });
            if (entryError is null) continue;
            brokenMods.Add(ModOfRoot(gmlRoots[entry]));
            Console.WriteLine($"[DR] ERROR {gml[entry]} does not compile:\n{entryError}");
        }
        var goodRoots = roots.Where(r => !brokenMods.Contains(ModOfRoot(r))).ToList();
        // Every file compiles alone (they only clash together), or no mod is left: run vanilla.
        if (brokenMods.Count == 0 || goodRoots.Count == 0) throw new ScriptException("GML import failed");
        Console.WriteLine($"[DR] ERROR mod(s) skipped for this data.win: {string.Join(", ", brokenMods.OrderBy(b => b, StringComparer.OrdinalIgnoreCase))}; " +
                          $"starting over with the other {goodRoots.Count} mod root(s)");
        Environment.Exit(RunAgain(goodRoots));
    }
    Console.WriteLine($"[DR] code OK ({gml.Count})");
}

// Compiles and links the named full replacements as one batch. null when it worked, else why not.
string ImportCode(IEnumerable<string> entries)
{
    try
    {
        var group = new UndertaleModLib.Compiler.CodeImportGroup(Data) { AutoCreateAssets = true };
        foreach (string entry in entries.OrderBy(k => k, StringComparer.Ordinal))
            group.QueueReplace(entry, File.ReadAllText(gml[entry]));
        var result = group.Import(false);
        return result.Successful ? null : result.PrintAllErrors(true);
    }
    catch (Exception e) { return $"{e.GetType().Name}: {e.Message}"; }
}

// Runs this same command line again with fewer mod roots and returns its exit code. The output is
// passed on (so it ends up in the same log), and the new process sends the result to DR_OUT_PIPE.
// Each run drops at least one mod, so this ends.
int RunAgain(List<string> goodRoots)
{
    var start = new System.Diagnostics.ProcessStartInfo(Environment.ProcessPath)
    {
        UseShellExecute = false, CreateNoWindow = true,
        RedirectStandardOutput = true, RedirectStandardError = true,
        StandardOutputEncoding = Console.OutputEncoding, StandardErrorEncoding = Console.OutputEncoding,
    };
    var commandLine = Environment.GetCommandLineArgs();
    // "dotnet x.dll ...": the first argument is the program and has to be passed on
    bool viaDotnet = Path.GetFileNameWithoutExtension(Environment.ProcessPath).Equals("dotnet", StringComparison.OrdinalIgnoreCase);
    foreach (string a in commandLine.Skip(viaDotnet ? 0 : 1)) start.ArgumentList.Add(a);
    start.Environment["DR_MOD_DIRS"] = string.Join(";", goodRoots);
    using var next = new System.Diagnostics.Process { StartInfo = start };
    next.OutputDataReceived += (_, line) => { if (line.Data != null) Console.WriteLine(line.Data); };
    next.ErrorDataReceived += (_, line) => { if (line.Data != null) Console.Error.WriteLine(line.Data); };
    next.Start();
    next.BeginOutputReadLine();
    next.BeginErrorReadLine();
    next.WaitForExit();   // also waits for the last output lines
    return next.ExitCode;
}

// ---------------------------------------------------------------- code: patches
// Applied after all full replacements, in mod load order, against the *current* code
// (so a patch stacks on top of another mod's replacement). Formats:
//   <entry>.append.gml / <entry>.prepend.gml   add code at the end / start
//   <entry>.patch     blocks:  >>> find | >>> find regex | >>> find first
//                              <old lines>
//                              >>> replace
//                              <new lines>
//                              >>> end
//                     find matches whole lines, ignoring indentation; all matches
//                     are replaced unless "find first". Lines outside blocks are ignored.
//   <entry>.diff or any .diff with "+++ b/<entry>.gml" headers (git diff output):
//                     each hunk's context/- lines are found (indentation-insensitive,
//                     line numbers ignored) and swapped for its context/+ lines.
//                     "+++ b/x.gml" with "--- /dev/null" creates the entry.
int patchFail = 0, patchOk = 0;
if (patchFiles.Count > 0)
{
    var dctx = new GlobalDecompileContext(Data);
    var current = new Dictionary<string, string>(StringComparer.Ordinal);   // entry -> patched source so far
    string Source(string entry, List<Edit> ops)
    {
        if (current.TryGetValue(entry, out var s)) return s;
        var code = Data.Code.ByName(entry);
        if (code is null)
        {
            if (!ops.All(o => o.Kind == "create" || o.Kind == "append" || o.Kind == "prepend"))
                throw new Exception($"code entry {entry} does not exist");
            return "";
        }
        if (code.ParentEntry is not null)
            throw new Exception($"{entry} is a child entry; patch its parent {code.ParentEntry.Name.Content}");
        string dec = new Underanalyzer.Decompiler.DecompileContext(dctx, code, Data.ToolInfo.DecompilerSettings).DecompileToString().Replace("\r\n", "\n");
        // after a full replacement redefines a function, the decompiler prints calls to it as
        // gml_Script_<name>(...); normalize back so patches written against vanilla still match
        return Regex.Replace(dec, @"\bgml_Script_([A-Za-z_][A-Za-z0-9_]*)(?=\s*\()", "$1");
    }
    var fileEntries = new List<(string file, List<string> entries)>();
    foreach (string pf in patchFiles)
    {
        string modTag = pf.Replace('\\', '/');
        try
        {
            var edits = ParsePatchFile(pf);
            var staged = new Dictionary<string, string>(StringComparer.Ordinal);
            foreach (var (entry, ops) in edits)
            {
                string src = Source(entry, ops);
                var hunks = ops.Where(o => o.Kind == "hunk").ToList();
                foreach (var op in ops.Where(o => o.Kind != "hunk")) src = ApplyEdit(src, op, entry);
                if (hunks.Count > 0) src = ApplyHunks(src, hunks, entry);
                staged[entry] = src;
            }
            foreach (var kv in staged) current[kv.Key] = kv.Value;   // a file applies all-or-nothing
            fileEntries.Add((modTag, staged.Keys.ToList()));
        }
        catch (Exception ex)
        {
            patchFail++;
            Console.WriteLine($"[DR] WARN patch FAILED {modTag}: {ex.Message}");
        }
    }
    // one compile pass for everything; on errors, retry entry by entry so one bad patch
    // doesn't take the rest down
    if (current.Count > 0)
    {
        var g = new UndertaleModLib.Compiler.CodeImportGroup(Data) { AutoCreateAssets = true };
        foreach (var kv in current.OrderBy(k => k.Key, StringComparer.Ordinal)) g.QueueReplace(kv.Key, kv.Value);
        var r = g.Import(false);
        if (r.Successful) patchOk = current.Count;
        else
        {
            Console.WriteLine("[DR] WARN batch patch compile failed, retrying one by one");
            foreach (var kv in current.OrderBy(k => k.Key, StringComparer.Ordinal))
            {
                var g1 = new UndertaleModLib.Compiler.CodeImportGroup(Data) { AutoCreateAssets = true };
                g1.QueueReplace(kv.Key, kv.Value);
                var r1 = g1.Import(false);
                if (r1.Successful) patchOk++;
                else { patchFail++; Console.WriteLine($"[DR] WARN patched {kv.Key} does not compile (skipped):\n{r1.PrintAllErrors(true)}"); }
            }
        }
    }
    Console.WriteLine($"[DR] patches: {patchOk} entr(y/ies) patched from {fileEntries.Count} file(s), {patchFail} failure(s)");
}


Dictionary<string, List<Edit>> ParsePatchFile(string path)
{
    var res = new Dictionary<string, List<Edit>>(StringComparer.Ordinal);
    void Add(string e, Edit ed) { if (!res.TryGetValue(e, out var l)) res[e] = l = new(); l.Add(ed); }
    string fn = Path.GetFileName(path);
    string text = File.ReadAllText(path).Replace("\r\n", "\n");
    if (fn.EndsWith(".append.gml", StringComparison.OrdinalIgnoreCase))
    { Add(fn[..^".append.gml".Length], new Edit("append", null, text)); return res; }
    if (fn.EndsWith(".prepend.gml", StringComparison.OrdinalIgnoreCase))
    { Add(fn[..^".prepend.gml".Length], new Edit("prepend", null, text)); return res; }

    var lines = text.Split('\n');
    if (fn.EndsWith(".patch", StringComparison.OrdinalIgnoreCase))
    {
        string entry = Path.GetFileNameWithoutExtension(fn);
        int i = 0, blocks = 0;
        while (i < lines.Length)
        {
            string h = lines[i].Trim();
            if (!h.StartsWith(">>> find", StringComparison.OrdinalIgnoreCase)) { i++; continue; }
            string mode = h.Substring(8).Trim().ToLowerInvariant();
            var find = new List<string>(); var repl = new List<string>();
            i++;
            while (i < lines.Length && !lines[i].Trim().Equals(">>> replace", StringComparison.OrdinalIgnoreCase)) find.Add(lines[i++]);
            if (i >= lines.Length) throw new Exception($"{fn}: '>>> find' without '>>> replace'");
            i++;
            while (i < lines.Length && !lines[i].Trim().Equals(">>> end", StringComparison.OrdinalIgnoreCase)) repl.Add(lines[i++]);
            if (i >= lines.Length) throw new Exception($"{fn}: '>>> replace' without '>>> end'");
            i++;
            Add(entry, new Edit(mode == "regex" ? "regex" : "find", string.Join("\n", find), string.Join("\n", repl), mode != "first"));
            blocks++;
        }
        if (blocks == 0) throw new Exception($"{fn}: no '>>> find' blocks");
        return res;
    }

    // unified diff
    string target = Path.GetFileNameWithoutExtension(fn);
    bool fromNull = false;
    List<string> hf = null, hr = null;
    int hstart = 0, pendingBlank = 0;
    void Flush()
    {
        pendingBlank = 0;
        if (hf is null) return;
        if (fromNull) Add(target, new Edit("create", null, string.Join("\n", hr)));
        else Add(target, new Edit("hunk", string.Join("\n", hf), string.Join("\n", hr), false, hstart));
        hf = hr = null;
    }
    foreach (string raw in lines)
    {
        if (raw.StartsWith("diff ") || raw.StartsWith("index ")) { Flush(); continue; }
        if (raw.StartsWith("--- ")) { Flush(); fromNull = raw.Contains("/dev/null"); continue; }
        if (raw.StartsWith("+++ "))
        {
            string p = raw.Substring(4).Trim();
            int tab = p.IndexOf('\t'); if (tab >= 0) p = p[..tab];
            if (p != "/dev/null") target = Path.GetFileNameWithoutExtension(p.Replace('\\', '/').Split('/').Last());
            continue;
        }
        if (raw.StartsWith("@@"))
        {
            Flush(); hf = new(); hr = new();
            var hm = Regex.Match(raw, @"^@@ -(\d+)");
            hstart = hm.Success ? int.Parse(hm.Groups[1].Value) : 0;
            continue;
        }
        if (hf is null || raw.StartsWith("\\")) continue;
        // bare empty lines: context only if more hunk lines follow (not the file's trailing newline)
        if (raw.Length == 0) { pendingBlank++; continue; }
        for (; pendingBlank > 0; pendingBlank--) { hf.Add(""); hr.Add(""); }
        char c = raw[0]; string body = raw.Substring(1);
        if (c == ' ') { hf.Add(body); hr.Add(body); }
        else if (c == '-') hf.Add(body);
        else if (c == '+') hr.Add(body);
    }
    Flush();
    if (res.Count == 0) throw new Exception($"{fn}: no hunks");
    return res;
}

string ApplyEdit(string src, Edit e, string entry)
{
    switch (e.Kind)
    {
        case "create": return e.Replace;
        case "append": return src.TrimEnd('\n') + "\n" + e.Replace;
        case "prepend": return e.Replace.TrimEnd('\n') + "\n" + src;
    }
    Regex rx;
    if (e.Kind == "regex") rx = new Regex(e.Find, RegexOptions.Multiline | RegexOptions.CultureInvariant);
    else
    {
        var fl = e.Find.Split('\n').ToList();
        while (fl.Count > 0 && fl[0].Trim().Length == 0) fl.RemoveAt(0);
        while (fl.Count > 0 && fl[^1].Trim().Length == 0) fl.RemoveAt(fl.Count - 1);
        if (fl.Count == 0) throw new Exception("empty find block");
        string pat = "^" + string.Join("\n", fl.Select(l => l.Trim().Length == 0 ? @"[ \t]*" : @"[ \t]*" + Regex.Escape(l.Trim()) + @"[ \t]*")) + @"(?=\n|\z)";
        rx = new Regex(pat, RegexOptions.Multiline | RegexOptions.CultureInvariant);
    }
    int n = rx.Matches(src).Count;
    if (n == 0)
    {
        string first = e.Find.Split('\n').Select(l => l.Trim()).FirstOrDefault(l => l.Length > 0) ?? "";
        throw new Exception($"{entry}: find text not found (first line: \"{first}\")");
    }
    if (e.Kind == "regex") return rx.Replace(src, e.Replace);
    string rep = e.Replace;
    // keep the indentation of the matched first line for the replacement's unindented lines
    return e.All ? rx.Replace(src, m => Reindent(m.Value, rep)) : rx.Replace(src, m => Reindent(m.Value, rep), 1);
}

// Unified-diff hunks: line based, whitespace-insensitive matching, applied top to bottom.
// Each hunk is searched nearest to its "@@ -N" hint (shifted by earlier hunks), like
// `git apply`, so repeated code blocks bind to the right place. Replacement lines keep the
// diff's own indentation.
string ApplyHunks(string src, List<Edit> hunks, string entry)
{
    var lines = src.Split('\n').ToList();
    int offset = 0, floor = 0;
    foreach (var h in hunks.OrderBy(h => h.OldStart))
    {
        var find = h.Find.Length == 0 ? new List<string>() : h.Find.Split('\n').ToList();
        var repl = h.Replace.Length == 0 ? new List<string>() : h.Replace.Split('\n').ToList();
        int hint = Math.Max(0, h.OldStart - 1 + offset);
        int at = -1;
        if (find.Count == 0) at = Math.Min(hint, lines.Count);
        else
        {
            var ft = find.Select(l => l.Trim()).ToList();
            bool Match(int p) { for (int j = 0; j < ft.Count; j++) if (lines[p + j].Trim() != ft[j]) return false; return true; }
            int max = lines.Count - ft.Count;
            for (int d = 0; d <= Math.Max(hint, max - hint) && at < 0; d++)
            {
                if (hint + d <= max && hint + d >= floor && Match(hint + d)) at = hint + d;
                else if (d > 0 && hint - d >= floor && hint - d <= max && Match(hint - d)) at = hint - d;
            }
        }
        if (at < 0)
        {
            string first = find.Select(l => l.Trim()).FirstOrDefault(l => l.Length > 0) ?? "";
            throw new Exception($"{entry}: diff hunk @@ -{h.OldStart} not found (first line: \"{first}\")");
        }
        lines.RemoveRange(at, find.Count);
        lines.InsertRange(at, repl);
        offset += (at - hint) + repl.Count - find.Count;
        floor = at + repl.Count;
    }
    return string.Join("\n", lines);
}

string Reindent(string matched, string rep)
{
    string indent = new string(matched.TakeWhile(ch => ch == ' ' || ch == '\t').ToArray());
    var rl = rep.Split('\n');
    int common = rl.Where(l => l.Trim().Length > 0).Select(l => l.TakeWhile(ch => ch == ' ' || ch == '\t').Count()).DefaultIfEmpty(0).Min();
    return string.Join("\n", rl.Select(l => l.Trim().Length == 0 ? "" : indent + l.Substring(Math.Min(common, l.Length))));
}

Console.WriteLine("[DR] import OK");

#if DR_LOOSEMODCOMPILER
// A VM data.win that calls a ModHost built-in exits at load ("Unable to find function") when
// ModHost is not installed: <game>\mods\aurie\ModHost.dll, found above the mod roots.
var usedBuiltins = GmlObjectCompiler.ObjectCompiler.UsedModloaderBuiltins(Data);
if (usedBuiltins.Count > 0)
{
    string modHost = null;
    for (var d = roots.Count > 0 ? new DirectoryInfo(roots[0]) : null; d != null && modHost == null; d = d.Parent)
        if (Directory.Exists(Path.Combine(d.FullName, "aurie")))
            modHost = Path.Combine(d.FullName, "aurie", "ModHost.dll");
    if (modHost != null && !File.Exists(modHost))
        Console.WriteLine($"[DR] WARN mod code calls {string.Join(", ", usedBuiltins)}, but {modHost} is missing: the game will stop at load with \"Unable to find function\". Install ModHost.");
}
#endif

// ---------------------------------------------------------------- hand back to the loader
string pipe = Environment.GetEnvironmentVariable("DR_OUT_PIPE");
if (!string.IsNullOrEmpty(pipe))
{
    using var ms = new MemoryStream();
    UndertaleIO.Write(ms, Data);
    using var fs = new FileStream(pipe, FileMode.Open, FileAccess.Write);
    fs.Write(BitConverter.GetBytes((long)ms.Length), 0, 8);
    ms.Position = 0;
    ms.CopyTo(fs);
    fs.Flush();
    Console.WriteLine($"[DR] sent {ms.Length} bytes to loader");
}

// Types last: this file is also compiled as a C# program (compiler/LooseModCompiler), where
// type declarations must follow all top-level statements.
record Edit(string Kind, string Find, string Replace, bool All = true, int OldStart = 0);
