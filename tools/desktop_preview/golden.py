#!/usr/bin/env python3
"""Makes PNG files of the scenes that preview.c rendered, and compares them
with the ones in golden/. After a change that is meant to be seen:
    make -C tools/desktop_preview golden
and look at the PNG files before you commit them.

    golden.py [--update] OUT_DIR GOLDEN_DIR"""
import struct
import sys
import zlib
from pathlib import Path

W, H = 320, 240


def png(palette, pixels):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    rows = b"".join(b"\0" + pixels[y * W : (y + 1) * W] for y in range(H))
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 3, 0, 0, 0))
        + chunk(b"PLTE", palette)
        + chunk(b"IDAT", zlib.compress(rows, 9))
        + chunk(b"IEND", b"")
    )


def picture(data):
    """What a PNG file from here shows, as RGB triplets, whatever zlib made of it"""
    at, parts = 8, {}
    while at < len(data):
        size, kind = struct.unpack_from(">I4s", data, at)
        parts[kind] = data[at + 8 : at + 8 + size]
        at += size + 12
    colours = parts[b"PLTE"]
    rows = zlib.decompress(parts[b"IDAT"])
    return [colours[i * 3 : i * 3 + 3] for y in range(H) for i in rows[y * (W + 1) + 1 :][:W]]


def main():
    update = "--update" in sys.argv
    out, golden = map(Path, [a for a in sys.argv[1:] if a != "--update"])
    failed, seen = [], set()
    for raw in sorted(out.glob("*.raw")):
        data = raw.read_bytes()
        pixels = data[512:]
        palette = b""
        for c in struct.unpack_from(f"<{max(pixels) + 1}H", data):
            r, g, b = c >> 11, c >> 5 & 63, c & 31
            palette += bytes([r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2])
        new = png(palette, pixels)
        name = raw.stem + ".png"
        seen.add(name)
        (out / name).write_bytes(new)
        old = golden / name
        same = old.exists() and picture(old.read_bytes()) == picture(new)
        if same:
            continue
        if update:
            old.write_bytes(new)
            print("updated", old)
        else:
            failed.append(name)
    for old in golden.glob("*.png"):
        if old.name in seen:
            continue
        if update:
            old.unlink()
            print("removed", old)
        else:
            failed.append(f"{old.name} (no such scene any more)")
    if failed:
        print("These scenes differ from golden/:", *failed, sep="\n  ")
        print(f"See {out}/. If they are meant to: make -C tools/desktop_preview golden")
        sys.exit(1)
    print(f"{len(seen)} scenes, all as in {golden}/")


if __name__ == "__main__":
    main()
