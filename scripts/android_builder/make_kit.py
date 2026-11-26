#!/usr/bin/env python3
"""The on-phone builder's kit (the APK's assets/builder/kit.zip): everything the app needs, besides Zig, to build the
game's code library (libspeedbreaker.so) on the player's phone from their own default.xex, and nothing of the game.

    python3 make_kit.py --build BUILD --ndk NDK --checkout SB --xenonrecomp XR --zig-lib ZIGLIB --out KIT_DIR
                        [--deps DEPS_DIR] [--zip kit.zip]

BUILD is a CMake build of this checkout for Android arm64 (SB_GAME=carbon, the release's options and profile: the one
whose libspeedbreaker.so we would ship), with its runtime built. No game is needed for it: --stub-ppc DIR writes an
empty ppc_recomp.0.cpp into DIR, to configure with -DSB_PPC_DIR=DIR, and --build-inputs builds just what the kit takes
(the runtime's objects and libraries; the game's code and the library itself never are). From it the kit takes:
  rt/       the runtime's objects and static libraries (ours, and the third parties' in THIRD_PARTY_NOTICES.md), in the
            link's order, their debug info stripped (their code unchanged)
  lib/      the NDK's pieces of the link: crtbegin_so.o/crtend_so.o, the system libraries' stubs (libc, libm, libdl,
            liblog, libandroid, libvulkan: API 28), libatomic.a, libunwind.a, the compiler's builtins
  sysroot/  the NDK's headers the recompiled code includes (bionic and libc++), only those (--deps: the .d files of a
            compile of every source)
  inc/      the other headers it includes: SIMDe, XenonRecomp's XenonUtils, runtime/cpu/indirect.h and guest_time.h
  config/   XenonRecomp's config for the USA Collector's Edition (carbon.toml, its switch tables) and ppc_context.h
  profile/  the PGO profile (counters of our own runs, no code)
  build.json  the compile and link commands, with @KIT@ (this folder), @ZIGLIB@ (Zig's lib folder, the compiler's own
            headers), @APPLIB@ (the app's native library folder: libSDL3.so, libc++_shared.so), @SRC@, @OBJ@, @OUT@
  ID        the kit's id: a hash of every file above; the library built with it carries it (the app compares it)

The same build.json drives the phone (BuilderService.java) and the PC (build_game_code.py): the same Zig (0.13.0), the
same commands, relative paths: the same objects and the same library.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import zipfile

XEX_SHA256 = "922c7a1a2fc77405c43aac5159ad67fb0414c872084abc3335c68dbb4bec1815"
# The USA Collector's Edition's executable layout, as XenonRecomp writes it into ppc_config.h (the runtime includes it
# and checks the image against it at its start, main.cpp): what --stub-ppc gives a build without the game.
PPC_CONFIG = """#pragma once
#ifndef PPC_CONFIG_H_INCLUDED
#define PPC_CONFIG_H_INCLUDED


#define PPC_IMAGE_BASE 0x82000000ull
#define PPC_IMAGE_SIZE 0x10D0000ull
#define PPC_CODE_BASE 0x82110000ull
#define PPC_CODE_SIZE 0xA25A64ull

#ifdef PPC_INCLUDE_DETAIL
#include "ppc_detail.h"
#endif

#endif
"""
XEX_SIZE = 4866048
ZIG = {"version": "0.13.0",
       "url": "https://files.pythonhosted.org/packages/b8/d9/d5e808cbfa20d6b566c27f3445fea30b5ec86d7b45dad237fdc7a8754f53/"
              "ziglang-0.13.0-py3-none-manylinux_2_17_aarch64.manylinux2014_aarch64.musllinux_1_1_aarch64.whl",
       "sha256": "5714a4d46f9246ba6180a0930e23df2bc8bc26e62b5fe0dc798b4afca1903308", "size": 77819666}


def ninja_link(build: str) -> tuple[list[str], list[str], list[str]]:
    """The explicit inputs, LINK_FLAGS and LINK_LIBRARIES of libspeedbreaker.so in build.ninja."""
    text = open(os.path.join(build, "build.ninja"), encoding="utf-8").read().replace("$\n", "")
    m = re.search(r"^build runtime/libspeedbreaker\.so: \S+ (.*?)(?: \| .*)?$\n((?:  .*\n)+)", text, re.M)
    if not m:
        raise SystemExit("no libspeedbreaker.so in build.ninja")
    inputs = m.group(1).split(" || ")[0].split()
    vars_ = dict(re.findall(r"^  (\w+) = (.*)$", m.group(2), re.M))
    return inputs, vars_.get("LINK_FLAGS", "").split(), vars_.get("LINK_LIBRARIES", "").split()


def ninja_recomp_flags(build: str) -> tuple[list[str], list[str], list[str]]:
    """FLAGS, DEFINES and INCLUDES of one of the recompiled sources (they are all the same)."""
    text = open(os.path.join(build, "build.ninja"), encoding="utf-8").read().replace("$\n", "")
    m = re.search(r"^build recomp/CMakeFiles/NfsmwRecompLib\.dir/\S*ppc_recomp\.0\.cpp\.o: .*\n((?:  .*\n)+)", text, re.M)
    if not m:
        raise SystemExit("no ppc_recomp.0.cpp in build.ninja")
    v = dict(re.findall(r"^  (\w+) = (.*)$", m.group(1), re.M))
    return v.get("FLAGS", "").split(), v.get("DEFINES", "").split(), v.get("INCLUDES", "").split()


def tool(ndk: str, name: str) -> str:
    base = os.path.join(ndk, "toolchains", "llvm", "prebuilt")
    host = sorted(os.listdir(base))[0]
    exe = os.path.join(base, host, "bin", name + (".exe" if os.name == "nt" else ""))
    return exe


def copy(src: str, dst: str) -> None:
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copyfile(src, dst)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--build")
    ap.add_argument("--ndk")
    ap.add_argument("--checkout")
    ap.add_argument("--xenonrecomp")
    ap.add_argument("--deps", help="folder with the .d files of a compile of every recompiled source")
    ap.add_argument("--headers", help="the headers' list instead of --deps (kit_headers.txt beside this script: the "
                                      "headers the Collector's Edition's code includes, from such a compile)")
    ap.add_argument("--write-headers", help="with --deps: write the headers' list here")
    ap.add_argument("--out")
    ap.add_argument("--zip")
    ap.add_argument("--stub-ppc", help="only write an empty ppc_recomp.0.cpp into this folder (to configure without the game)")
    ap.add_argument("--build-inputs", action="store_true", help="build the runtime's objects and libraries first")
    ap.add_argument("--cmake", default="cmake")
    ap.add_argument("--jobs", type=int, default=8, help="--build-inputs: compilers at a time")
    a = ap.parse_args()
    if a.stub_ppc:
        # what the runtime includes of XenonRecomp's output: ppc_config.h (above) and ppc_context.h (XenonRecomp's
        # template behind the two lines it writes first); and an empty source, the recompiled code's place
        if not a.xenonrecomp:
            ap.error("--stub-ppc needs --xenonrecomp (its XenonUtils/ppc_context.h)")
        os.makedirs(a.stub_ppc, exist_ok=True)
        with open(os.path.join(a.stub_ppc, "ppc_config.h"), "w", newline="\n") as f:
            f.write(PPC_CONFIG)
        template = open(os.path.join(a.xenonrecomp, "XenonUtils", "ppc_context.h"), "rb").read().replace(b"\r\n", b"\n")
        with open(os.path.join(a.stub_ppc, "ppc_context.h"), "wb") as f:
            f.write(b'#pragma once\n#include "ppc_config.h"\n\n' + template)
        with open(os.path.join(a.stub_ppc, "ppc_recomp.0.cpp"), "w", newline="\n") as f:
            f.write("// empty: configures the build for the builder's kit (scripts/android_builder/make_kit.py)\n")
        print(f"configure with -DSB_PPC_DIR={os.path.abspath(a.stub_ppc)}")
        return
    if not (a.build and a.ndk and a.checkout and a.xenonrecomp and a.out):
        ap.error("--build, --ndk, --checkout, --xenonrecomp and --out are needed")
    build, ndk, sb, xr, out = (os.path.abspath(p) for p in (a.build, a.ndk, a.checkout, a.xenonrecomp, a.out))
    prebuilt = os.path.join(ndk, "toolchains", "llvm", "prebuilt")
    llvm = os.path.join(prebuilt, sorted(os.listdir(prebuilt))[0])
    sysroot = os.path.join(llvm, "sysroot")
    usrlib = os.path.join(sysroot, "usr", "lib", "aarch64-linux-android")
    objcopy = tool(ndk, "llvm-objcopy")
    if os.path.exists(out):
        shutil.rmtree(out)
    os.makedirs(out)

    # ---- the runtime: objects and libraries in the link's order
    inputs, link_flags, link_libs = ninja_link(build)
    if a.build_inputs:
        targets = inputs + [l for l in link_libs if l.endswith(".a") and not os.path.isabs(l)
                            and not l.replace("\\", "/").endswith("recomp/libNfsmwRecompLib.a")]
        subprocess.run([a.cmake, "--build", build, "--parallel", str(a.jobs), "--target"] + targets, check=True)
    link: list[str] = ["-EL", "--fix-cortex-a53-843419", "-z", "now", "-z", "relro", "-z", "max-page-size=4096",
                       "--hash-style=gnu", "--eh-frame-hdr", "-m", "aarch64linux", "-shared", "-o", "@OUT@",
                       "@KIT@/lib/crtbegin_so.o"]
    # (what the NDK's clang driver passes ld.lld for -shared --target=aarch64-none-linux-android28: its -### output)
    i = 0
    while i < len(link_flags):  # -Wl,a,b and -Xlinker x, in their order; driver-only flags dropped
        f = link_flags[i]
        if f.startswith("-Wl,"):
            link += f[4:].split(",")
        elif f == "-Xlinker" and i + 1 < len(link_flags):
            i += 1
            if not link_flags[i].startswith("--dependency-file"):
                link.append(link_flags[i])
        i += 1
    link += ["-soname", "libspeedbreaker.so"]
    rt = os.path.join(out, "rt")
    n = 0
    for obj in inputs:
        n += 1
        name = f"{n:03d}_{os.path.basename(obj)}"
        os.makedirs(rt, exist_ok=True)
        subprocess.run([objcopy, "--strip-debug", os.path.join(build, obj), os.path.join(rt, name)], check=True)
        link.append("@KIT@/rt/" + name)
    game_at = None
    ndk_libs = {"-landroid": "libandroid.so", "-llog": "liblog.so", "-lm": "libm.so", "-ldl": "libdl.so", "-lc": "libc.so"}
    for lib in link_libs:
        low = lib.replace("\\", "/")
        if lib in ndk_libs:
            link.append("@KIT@/lib/" + ndk_libs[lib])
        elif lib == "-pthread":
            continue
        elif lib == "-latomic":
            link.append("@KIT@/lib/libatomic.a")
        elif low.endswith("recomp/libNfsmwRecompLib.a"):
            game_at = len(link)
            link.append("@GAME@")
        elif low.endswith("/libSDL3.so"):
            link.append("@APPLIB@/libSDL3.so")
        elif low.endswith("/libvulkan.so"):
            link.append("@KIT@/lib/libvulkan.so")
        elif low.endswith(".a"):
            src = lib if os.path.isabs(lib) else os.path.join(build, lib)
            name = os.path.basename(lib)
            dst = os.path.join(rt, name)
            if not os.path.exists(dst):
                subprocess.run([objcopy, "--strip-debug", src, dst], check=True)
            link.append("@KIT@/rt/" + name)
        else:
            raise SystemExit(f"a library the kit doesn't know: {lib}")
    if game_at is None:
        raise SystemExit("the link has no recomp/libNfsmwRecompLib.a")
    # the C++ library the toolchain adds (c++_shared: libc++.so is a script for -lc++_shared), then the compiler's
    # own: as the driver's -### lists them
    link += ["@APPLIB@/libc++_shared.so", "@KIT@/lib/libm.so", "@KIT@/lib/libclang_rt.builtins-aarch64-android.a",
             "@KIT@/lib/libunwind.a", "@KIT@/lib/libdl.so", "@KIT@/lib/libc.so",
             "@KIT@/lib/libclang_rt.builtins-aarch64-android.a", "@KIT@/lib/libunwind.a", "@KIT@/lib/libdl.so",
             "@KIT@/lib/crtend_so.o"]
    lib = os.path.join(out, "lib")
    for f in ("crtbegin_so.o", "crtend_so.o", "libandroid.so", "liblog.so", "libm.so", "libdl.so", "libc.so", "libvulkan.so"):
        copy(os.path.join(usrlib, "28", f), os.path.join(lib, f))
    copy(os.path.join(llvm, "lib", "clang", "18", "lib", "linux", "aarch64", "libatomic.a"), os.path.join(lib, "libatomic.a"))
    copy(os.path.join(llvm, "lib", "clang", "18", "lib", "linux", "libclang_rt.builtins-aarch64-android.a"),
         os.path.join(lib, "libclang_rt.builtins-aarch64-android.a"))
    copy(os.path.join(llvm, "lib", "clang", "18", "lib", "linux", "aarch64", "libunwind.a"), os.path.join(lib, "libunwind.a"))

    # ---- the compile of the recompiled code: CMake's flags for NfsmwRecompLib, without debug info (-g0: the library
    # we ship is stripped of it anyway; the code is the same) or paths of this PC
    flags, defines, _includes = ninja_recomp_flags(build)
    compile = ["--target=aarch64-none-linux-android28", "--sysroot=@KIT@/sysroot", "-resource-dir", "@ZIGLIB@"]
    skip_next = False
    profile_src = None
    for i, f in enumerate(flags):
        if skip_next:
            skip_next = False
            continue
        if f == "-g" or f.startswith("-ffile-prefix-map"):
            continue
        if f == "-include":
            hdr = flags[i + 1].replace("\\", "/")
            name = hdr.split("/runtime/cpu/")[-1]
            copy(os.path.join(sb, "runtime", "cpu", name), os.path.join(out, "inc", "runtime", "cpu", name))
            compile += ["-include", "@KIT@/inc/runtime/cpu/" + name]
            skip_next = True
            continue
        if f.startswith("-fprofile-use="):
            profile_src = f[len("-fprofile-use="):]
            compile.append("-fprofile-use=@KIT@/profile/carbon.profdata")
            continue
        if f == "-fsplit-machine-functions":
            raise SystemExit("the build splits functions (SB_PGO_SPLIT_UNSAFE): it crashes on CPUs with pointer authentication")
        compile.append(f)
    compile += defines
    compile += ["-g0", "-Ippc", "-I@KIT@/inc/xenonutils", "-I@KIT@/inc/simde", "-c", "@SRC@", "-o", "@OBJ@"]
    if not profile_src:
        raise SystemExit("the build has no PGO profile (-DSB_PGO=<file>.profdata): the release is built with one")
    # The build's profile names the runtime's file-local functions by this checkout's path (scripts/pgo/source_root.py):
    # the kit's names them under a fixed root instead. The phone never compiles the runtime (only the game's code, whose
    # functions carry no path), so its objects are the same; the kit carries no folder of this computer, and its
    # COMPILE_ID doesn't change with the checkout it was built from (an update of the app only links again).
    os.makedirs(os.path.join(out, "profile"), exist_ok=True)
    subprocess.run([sys.executable, "-I", os.path.join(sb, "scripts", "pgo", "source_root.py"), tool(ndk, "llvm-profdata"),
                    profile_src, os.path.join(out, "profile", "carbon.profdata"), "/speedbreaker-carbon"], check=True)

    # ---- headers: the ones the recompiled code includes (--deps), else all of them
    def add_tree(src_root: str, dst_root: str, only: set[str] | None) -> int:
        k = 0
        for dirpath, _dirs, files in os.walk(src_root):
            for fn in files:
                p = os.path.join(dirpath, fn)
                dst = os.path.join(dst_root, os.path.relpath(p, src_root))
                if only is not None and os.path.relpath(dst, out).replace("\\", "/") not in only:
                    continue
                copy(p, dst)
                k += 1
        return k
    # (--deps: the .d files of build_game_code.py --deps, made with an earlier kit: each header's path in that kit,
    # ../kit/<path in the kit>)
    used: set[str] | None = None
    if a.deps:
        used = set()
        for fn in os.listdir(a.deps):
            if not fn.endswith(".d"):
                continue
            text = open(os.path.join(a.deps, fn), encoding="utf-8").read().replace("\\\n", " ")
            for tok in text.split(":", 1)[-1].split():
                m = re.search(r"(?:^|/)kit/(.+)$", os.path.normpath(tok.replace("\\ ", " ")).replace("\\", "/"))
                if m:
                    used.add(m.group(1))
        if not used:
            raise SystemExit(f"--deps {a.deps}: no header of a kit in its .d files")
        if a.write_headers:
            with open(a.write_headers, "w", encoding="utf-8", newline="\n") as f:
                f.write("# The headers the recompiled code of the USA Collector's Edition includes (make_kit.py --deps of a\n"
                        "# compile of all of it): the builder's kit carries only these (make_kit.py --headers).\n")
                f.write("".join(h + "\n" for h in sorted(used)))
    elif a.headers:
        used = {line.strip() for line in open(a.headers, encoding="utf-8") if line.strip() and not line.startswith("#")}
    nh = add_tree(os.path.join(sysroot, "usr", "include"), os.path.join(out, "sysroot", "usr", "include"), used)
    ns = add_tree(os.path.join(xr, "thirdparty", "simde"), os.path.join(out, "inc", "simde"), used)
    nx = add_tree(os.path.join(xr, "XenonUtils"), os.path.join(out, "inc", "xenonutils"),
                  used if used is not None else None)
    os.makedirs(os.path.join(out, "config"), exist_ok=True)
    with open(os.path.join(out, "config", "ppc_context.h"), "wb") as f:  # (LF, whatever the checkout's line ends)
        f.write(open(os.path.join(xr, "XenonUtils", "ppc_context.h"), "rb").read().replace(b"\r\n", b"\n"))
    for f in ("carbon.toml", "switch_tables.toml"):
        copy(os.path.join(sb, "config", "carbon", f), os.path.join(out, "config", f))
    # (licences of what the kit carries)
    for f, dst in ((os.path.join(xr, "LICENSE.md"), "licenses/XenonRecomp.md"),
                   (os.path.join(xr, "thirdparty", "simde", "COPYING"), "licenses/simde.txt"),
                   (os.path.join(sb, "COPYING"), "licenses/COPYING"),
                   (os.path.join(sb, "THIRD_PARTY_NOTICES.md"), "licenses/THIRD_PARTY_NOTICES.md")):
        if os.path.isfile(f):
            copy(f, os.path.join(out, dst))

    spec = {
        "format": 1,
        "xex": {"sha256": XEX_SHA256, "size": XEX_SIZE},
        "zig": ZIG,
        "compile": compile,
        # (@GAME@: the recompiled code's objects in one archive, as CMake's libNfsmwRecompLib.a: `zig ar qc`, its
        # members in this order, the sources' names sorted as CMake's GLOB sorts them; an archive, not --start-lib,
        # so that --exclude-libs ALL keeps its symbols out of the library's dynamic symbol table, as CMake's)
        "archive": ["--format=gnu", "qcD", "@GAME@"],
        "link": link,
        "translate": ["@KIT@/config/carbon.toml", "@KIT@/config/ppc_context.h"],
    }
    with open(os.path.join(out, "build.json"), "w", encoding="utf-8", newline="\n") as f:
        json.dump(spec, f, indent=1)
        f.write("\n")
    # ---- the ids: COMPILE_ID what the objects are made with (the compile command, the headers, the profile: a kit
    # with the same one only links again), ID every file's path and content
    def tree_hash(roots: list[str], extra: bytes = b"") -> str:
        h = hashlib.sha256(extra)
        for r in roots:
            for dirpath, _dirs, files in sorted(os.walk(os.path.join(out, r))):
                for fn in sorted(files):
                    p = os.path.join(dirpath, fn)
                    h.update(os.path.relpath(p, out).replace("\\", "/").encode() + b"\0")
                    with open(p, "rb") as fh:
                        h.update(hashlib.sha256(fh.read()).digest())
        return h.hexdigest()[:16]
    with open(os.path.join(out, "COMPILE_ID"), "w", newline="\n") as f:
        f.write(tree_hash(["sysroot", "inc", "profile"], json.dumps(spec["compile"]).encode()) + "\n")
    h = hashlib.sha256()
    for dirpath, _dirs, files in sorted(os.walk(out)):
        for fn in sorted(files):
            p = os.path.join(dirpath, fn)
            rel = os.path.relpath(p, out).replace("\\", "/")
            h.update(rel.encode() + b"\0")
            with open(p, "rb") as fh:
                h.update(hashlib.sha256(fh.read()).digest())
    kit_id = h.hexdigest()[:16]
    with open(os.path.join(out, "ID"), "w", newline="\n") as f:
        f.write(kit_id + "\n")
    size = sum(os.path.getsize(os.path.join(d, f)) for d, _s, fs in os.walk(out) for f in fs)
    print(f"kit {kit_id}: {len(os.listdir(rt))} runtime files, {nh} system headers, {ns} SIMDe, {nx} XenonUtils, "
          f"{size >> 20} MB")
    if a.zip:
        with zipfile.ZipFile(a.zip, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for dirpath, _dirs, files in sorted(os.walk(out)):
                for fn in sorted(files):
                    p = os.path.join(dirpath, fn)
                    z.write(p, os.path.relpath(p, out).replace("\\", "/"))
        print(f"{a.zip}: {os.path.getsize(a.zip) >> 20} MB")


if __name__ == "__main__":
    main()
