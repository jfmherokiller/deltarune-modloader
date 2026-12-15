#!/usr/bin/env python3
"""List, extract or replace sounds in a GameMaker audio group file (audiogroupN.dat / <group>.dat).

An audio group file is a FORM with one AUDO chunk: a count, a pointer table (absolute file
offsets), then entries of {u32 length, bytes}, each 4-byte aligned. A SOND entry in data.win
names its group (GroupID) and its index in that group's AUDO list (AudioID).

  audiogroup_dat.py list    <group.dat> [--data data.win [--group <id>]]   # index, size, magic (+ name)
  audiogroup_dat.py extract <group.dat> <index> <out file>
  audiogroup_dat.py replace <group.dat> <out.dat> <index>=<file> [<index>=<file> ...]

`replace` keeps every other entry byte for byte; rebuilding with no replacements reproduces
the original file exactly (checked on Dwarf Eats Mountain's audioSounds.dat). Replacing a sound
here keeps it in its group, which the runner requires: moving one SOND entry to another group
leaves a hole in the group file, and audio_group_load then stops with "An audio asset from the
given audio group with the given index could not be found" (GM 2024.14, RE/12).

Note for 2024.6+ data.win: SOND also stores AudioLength, which audio_sound_length() returns.
Playback uses the replaced data, but that metadata keeps the old length unless data.win is
patched too.
Stdlib only.
"""
import struct
import sys


def read_group(data: bytes) -> list[bytes]:
    if data[:4] != b"FORM" or data[8:12] != b"AUDO":
        raise ValueError("not an audio group file (FORM/AUDO expected)")
    count = struct.unpack_from("<I", data, 16)[0]
    entries = []
    for i in range(count):
        p = struct.unpack_from("<I", data, 20 + 4 * i)[0]
        n = struct.unpack_from("<I", data, p)[0]
        entries.append(data[p + 4:p + 4 + n])
    return entries


def write_group(entries: list[bytes]) -> bytes:
    body = bytearray(struct.pack("<I", len(entries)) + b"\0" * (4 * len(entries)))
    for i, e in enumerate(entries):
        while (16 + len(body)) % 4:
            body += b"\0"
        struct.pack_into("<I", body, 4 + 4 * i, 16 + len(body))
        body += struct.pack("<I", len(e)) + e
    return b"FORM" + struct.pack("<I", 8 + len(body)) + b"AUDO" + struct.pack("<I", len(body)) + bytes(body)


def sound_names(data_win: str) -> dict[tuple[int, int], str]:
    """(group id, audio id) -> sound name, from data.win's SOND chunk."""
    d = open(data_win, "rb").read()
    off, chunks = 8, {}
    while off < len(d):
        chunks[d[off:off + 4]] = off + 8
        off += 8 + struct.unpack_from("<I", d, off + 4)[0]
    base = chunks[b"SOND"]
    names = {}
    for i in range(struct.unpack_from("<I", d, base)[0]):
        p = struct.unpack_from("<I", d, base + 4 + 4 * i)[0]
        name, _flags, _type, _file, _eff, _vol, _pitch, group, audio = struct.unpack_from("<IIIIIfiii", d, p)
        names[(group, audio)] = d[name:d.index(b"\0", name)].decode()
    return names


def main(argv: list[str]) -> int:
    if len(argv) < 3:
        print(__doc__)
        return 2
    cmd, path = argv[1], argv[2]
    entries = read_group(open(path, "rb").read())
    if cmd == "list":
        names, group = {}, None
        if "--data" in argv:
            names = sound_names(argv[argv.index("--data") + 1])
            # the group id is not stored in the file: pick the group whose ids fit this file
            # (or pass --group <id>, the AGRP index)
            if "--group" in argv:
                group = int(argv[argv.index("--group") + 1])
            else:
                groups = {g for (g, _a) in names}
                fits = [g for g in groups if max(a for (gg, a) in names if gg == g) == len(entries) - 1]
                group = fits[0] if len(fits) == 1 else None
        for i, e in enumerate(entries):
            label = names.get((group, i), "") if group is not None else ""
            print(f"{i:4} {len(e):10} {e[:4]!r:10} {label}")
        return 0
    if cmd == "extract":
        open(argv[4], "wb").write(entries[int(argv[3])])
        return 0
    if cmd == "replace":
        out = argv[3]
        for spec in argv[4:]:
            idx, file = spec.split("=", 1)
            blob = open(file, "rb").read()
            if blob[:4] not in (b"RIFF", b"OggS"):
                raise ValueError(f"{file}: not a RIFF WAVE or Ogg file")
            entries[int(idx)] = blob
        open(out, "wb").write(write_group(entries))
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
