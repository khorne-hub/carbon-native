#!/usr/bin/env python3
"""The on-phone builder's steps on a PC: the game's code library (libspeedbreaker.so) from your own default.xex, with
the kit the APK carries (make_kit.py) and the same Zig, so the library is the one the app builds on the phone (the
reference the phone's is compared with). The app does the same in BuilderService.java.

    python3 build_game_code.py --kit KIT_DIR --xex default.xex --xenonrecomp XENONRECOMP[.exe] --zig ZIG[.exe]
                               --root WORK_ROOT [--jobs N] [--deps]

WORK_ROOT gets work/ (the translated code and its objects: they stay, a second run compiles only what is missing) and
libspeedbreaker.so with libspeedbreaker.id. The kit is used from where it is (its path is given as relative to work/).
--deps writes each object's .d file (make_kit.py --deps prunes the kit's headers with them).
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
import subprocess
import sys
import time


def sha256(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def hash_list(folder: str, names: list[str], suffix: str, out: str) -> str:
    """Each file's SHA-256 (sha256sum's lines, into out) and one of those lines: BuilderService.hashList's."""
    lines = "".join(f"{sha256(os.path.join(folder, n + suffix))}  {n}{suffix}\n" for n in names)
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write(lines)
    return hashlib.sha256(lines.encode()).hexdigest()[:16]


def expand(args: list[str], subst: dict[str, str]) -> list[str]:
    out = []
    for a in args:
        for k, v in subst.items():
            a = a.replace(k, v)
        out.append(a)
    return out


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--kit", required=True)
    ap.add_argument("--xex", required=True)
    ap.add_argument("--xenonrecomp", required=True)
    ap.add_argument("--zig", required=True)
    ap.add_argument("--root", required=True)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--deps", action="store_true")
    ap.add_argument("--applib", help="libSDL3.so and libc++_shared.so as the APK carries them (default: <kit>/../applib)")
    a = ap.parse_args()
    root = os.path.abspath(a.root)
    work = os.path.join(root, "work")
    os.makedirs(os.path.join(work, "ppc"), exist_ok=True)
    os.makedirs(os.path.join(work, "obj"), exist_ok=True)
    kit = os.path.relpath(os.path.abspath(a.kit), work).replace("\\", "/")
    spec = json.load(open(os.path.join(a.kit, "build.json"), encoding="utf-8"))
    kit_id = open(os.path.join(a.kit, "ID")).read().strip()
    zig = os.path.abspath(a.zig)
    ziglib = os.path.join(os.path.dirname(zig), "lib")
    t0 = time.time()

    # 1. the executable: the USA Collector's Edition's only
    size, digest = os.path.getsize(a.xex), sha256(a.xex)
    if size != spec["xex"]["size"] or digest != spec["xex"]["sha256"]:
        raise SystemExit(f"{a.xex}: {size} bytes, SHA-256 {digest}: not the USA Collector's Edition's default.xex")
    print(f"default.xex: USA Collector's Edition ({digest[:16]})")

    # 2. translate (XenonRecomp: its config with this run's paths)
    toml_src = os.path.join(a.kit, "config", "carbon.toml")
    lines = []
    for line in open(toml_src, encoding="utf-8"):
        if line.startswith("file_path ="):
            line = 'file_path = "%s"\n' % os.path.abspath(a.xex).replace("\\", "/")
        elif line.startswith("out_directory_path ="):
            line = 'out_directory_path = "ppc"\n'
        elif line.startswith("switch_table_file_path ="):
            line = 'switch_table_file_path = "%s"\n' % os.path.abspath(os.path.join(a.kit, "config", "switch_tables.toml")).replace("\\", "/")
        lines.append(line)
    with open(os.path.join(work, "carbon.toml"), "w", encoding="utf-8", newline="\n") as f:
        f.writelines(lines)
    t = time.time()
    r = subprocess.run([a.xenonrecomp, "carbon.toml", os.path.abspath(os.path.join(a.kit, "config", "ppc_context.h"))],
                       cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    if r.returncode != 0 or not os.path.isfile(os.path.join(work, "ppc", "ppc_func_mapping.cpp")):
        print(r.stdout[-3000:])
        raise SystemExit("XenonRecomp failed")
    sources = sorted(f for f in os.listdir(os.path.join(work, "ppc")) if f.endswith(".cpp"))
    print(f"translated: {len(sources)} files in {time.time() - t:.0f} s; SHA-256 of them all "
          f"{hash_list(os.path.join(work, 'ppc'), sources, '', os.path.join(work, 'translated.sha256'))}")

    # 3. compile (what is missing or older than its source)
    def one(src: str) -> tuple[str, float, str]:
        obj = f"obj/{src}.o"
        if os.path.isfile(os.path.join(work, obj)) and os.path.getmtime(os.path.join(work, obj)) >= os.path.getmtime(os.path.join(work, "ppc", src)):
            return src, 0.0, ""
        cmd = [zig, "clang"] + expand(spec["compile"], {"@KIT@": kit, "@ZIGLIB@": ziglib, "@SRC@": f"ppc/{src}",
                                                         "@OBJ@": obj + ".part"})
        if a.deps:
            cmd += ["-MD", "-MF", f"obj/{src}.d"]
        s = time.time()
        p = subprocess.run(cmd, cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
        if p.returncode != 0:
            return src, -1.0, p.stdout[-4000:]
        os.replace(os.path.join(work, obj + ".part"), os.path.join(work, obj))
        return src, time.time() - s, p.stdout.strip()
    t = time.time()
    done = 0
    with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
        for src, secs, text in ex.map(one, sources):
            done += 1
            if secs < 0:
                raise SystemExit(f"{src}: the compile failed:\n{text}")
            if text:
                print(f"{src}: {text[:400]}")
            if done % 25 == 0 or done == len(sources):
                print(f"compiled {done}/{len(sources)} ({time.time() - t:.0f} s)", flush=True)

    print(f"compiled in {time.time() - t:.0f} s; SHA-256 of them all "
          f"{hash_list(os.path.join(work, 'obj'), sources, '.o', os.path.join(work, 'objects.sha256'))}")

    # 4. the archive and the link
    t = time.time()
    lib = os.path.join(work, "libNfsmwRecompLib.a")
    if os.path.exists(lib):
        os.remove(lib)
    subprocess.run([zig, "ar"] + expand(spec["archive"], {"@GAME@": "libNfsmwRecompLib.a"}) + [f"obj/{s}.o" for s in sources],
                   cwd=work, check=True)
    applib_dir = os.path.abspath(a.applib or os.path.join(a.kit, "..", "applib"))
    if not os.path.isfile(os.path.join(applib_dir, "libSDL3.so")):
        raise SystemExit(f"no libSDL3.so in {applib_dir} (libSDL3.so and libc++_shared.so as the APK carries them)")
    applib = applib_dir.replace("\\", "/")
    out = "libspeedbreaker.so.part"
    cmd = [zig, "ld.lld"] + expand(spec["link"], {"@KIT@": kit, "@APPLIB@": applib, "@GAME@": "libNfsmwRecompLib.a",
                                                  "@OUT@": out})
    p = subprocess.run(cmd, cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    if p.returncode != 0:
        print(p.stdout[-4000:])
        raise SystemExit("the link failed")
    final = os.path.join(root, "libspeedbreaker.so")
    os.replace(os.path.join(work, out), final)
    with open(os.path.join(root, "libspeedbreaker.id"), "w", newline="\n") as f:
        f.write(f"{kit_id} {digest}\n")
    print(f"linked in {time.time() - t:.0f} s: {final} ({os.path.getsize(final)} bytes, SHA-256 {sha256(final)[:16]}), "
          f"kit {kit_id}, {time.time() - t0:.0f} s in all")


if __name__ == "__main__":
    main()
