#!/usr/bin/env python3
"""Checks that what we publish (the builder's kit, the APK) carries nothing of the game.

    python3 scan_kit.py PATH... [--game-files DIR] [--image IMAGE.bin] [--xex default.xex] [--manifest carbon_manifest.txt]

Each PATH is a folder, a .zip or an .apk (opened as a zip). It reports, and exits 1 on any of them:
  - a file named as a game file (the manifest's 78 names), any .xex, libspeedbreaker.so, the recompiler's output
    (ppc_recomp.*, ppc_func_mapping.cpp, ppc_recomp_shared.h);
  - text with the recompiler's generated code in it (its function bodies: PPC_FUNC_IMPL(__imp__sub_..., ctx.r3.u64 = ...);
  - any 32 bytes in a row of the game's code or data: every 4-byte-aligned 32-byte window of the files given (the
    decrypted image, default.xex, and with --game-files each file of the disc up to --max-mb) that isn't a run of
    a few byte values is looked for at every 4-byte offset of every file scanned.
Runs on the release's kit and APK before they are published (ARMADOR.md).
"""
from __future__ import annotations

import argparse
import hashlib
import io
import os
import re
import sys
import zipfile

GENERATED = [re.compile(rb"PPC_FUNC_IMPL\(__imp__sub_[0-9A-F]{8}\)"), re.compile(rb"ctx\.r\d+\.u64 = "),
             re.compile(rb"PPC_STORE_U32\(ctx\.r\d+\.u32 \+ ")]
FORBIDDEN_NAMES = re.compile(r"(^|/)(ppc_recomp[^/]*|ppc_func_mapping\.cpp|libspeedbreaker\.so|[^/]*\.xex)$", re.I)
WIN = 32


def files_in(path: str):
    """(name, bytes) of every file in a folder, .zip or .apk (and in the zips inside those: the APK's kit.zip)."""
    if os.path.isdir(path):
        for d, _s, fs in os.walk(path):
            for f in fs:
                p = os.path.join(d, f)
                data = open(p, "rb").read()
                yield from expand(os.path.relpath(p, path).replace("\\", "/"), data)
    else:
        yield from expand(os.path.basename(path), open(path, "rb").read())


def expand(name: str, data: bytes):
    if name.lower().endswith((".zip", ".apk")) and data[:2] == b"PK":
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            for i in z.infolist():
                if not i.is_dir():
                    yield from expand(name + "!/" + i.filename, z.read(i))
    else:
        yield name, data


def interesting(w: bytes) -> bool:
    return len(set(w)) >= 10  # (not zeros, not a fill pattern, not a short repeated value)


def windows(data: bytes, step: int = 4):
    for i in range(0, len(data) - WIN + 1, step):
        w = data[i:i + WIN]
        if interesting(w):
            yield i, w


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("paths", nargs="+")
    ap.add_argument("--image", action="append", default=[], help="the decrypted game image, default.xex, ...")
    ap.add_argument("--game-files", help="the extracted disc: its files' chunks are looked for too")
    ap.add_argument("--max-mb", type=int, default=16, help="from each game file, at most this many MB (its start)")
    ap.add_argument("--manifest", help="carbon_manifest.txt: the game files' names")
    a = ap.parse_args()

    names = set()
    if a.manifest:
        for line in open(a.manifest, encoding="utf-8", errors="replace"):
            parts = line.split()
            for p in parts:
                if "." in p and "/" not in p and len(p) > 4:
                    names.add(p.lower())
                elif "/" in p:
                    names.add(p.rsplit("/", 1)[-1].lower())
    # the game's windows, as 8-byte digests (a set: some 10^7 of them for a few hundred MB)
    game: set[bytes] = set()
    sources = list(a.image)
    if a.game_files:
        for d, _s, fs in os.walk(a.game_files):
            for f in fs:
                sources.append(os.path.join(d, f))
    for src in sources:
        with open(src, "rb") as f:
            data = f.read(a.max_mb << 20)
        n0 = len(game)
        for _i, w in windows(data, 4):
            game.add(hashlib.blake2b(w, digest_size=8).digest())
        print(f"game: {os.path.basename(src)}: {len(data) >> 10} KB, {len(game) - n0} windows", file=sys.stderr)

    problems = []
    scanned = 0
    for path in a.paths:
        for name, data in files_in(path):
            scanned += 1
            low = name.lower()
            base = low.rsplit("/", 1)[-1]
            if FORBIDDEN_NAMES.search(low) or base in names:
                problems.append(f"name: {name}")
            for rx in GENERATED:
                m = rx.search(data)
                if m:
                    problems.append(f"generated code: {name}: {m.group(0)[:60]!r}")
                    break
            if game:
                hits = 0
                first = None
                for step_from in range(4):  # (every byte offset: a copy needn't be aligned as in the game)
                    for i in range(step_from, len(data) - WIN + 1, 4):
                        w = data[i:i + WIN]
                        if hashlib.blake2b(w, digest_size=8).digest() in game and interesting(w):
                            hits += 1
                            first = first if first is not None else i
                if hits:
                    problems.append(f"game bytes: {name}: {hits} windows of {WIN} bytes, the first at {first}")
    print(f"scanned {scanned} files in {', '.join(a.paths)}; {len(game)} windows of the game looked for")
    for p in problems:
        print("PROBLEM " + p)
    print("clean" if not problems else f"{len(problems)} problems")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
