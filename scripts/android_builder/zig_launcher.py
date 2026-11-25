#!/usr/bin/env python3
"""CMake's compiler launcher for the recompiled code when SB_RECOMP_ZIG is set (recomp/CMakeLists.txt): runs Zig's
clang instead of the compiler CMake names, with the same arguments and Zig's own headers (-resource-dir), so the
objects have the code the app's on-phone builder makes (BuilderService.java and build_game_code.py: the same Zig 0.13.0).

    python3 -I zig_launcher.py <zig> <the compiler CMake would run> <its arguments...>
"""
import os
import subprocess
import sys

zig = sys.argv[1]
lib = os.path.join(os.path.dirname(os.path.abspath(zig)), "lib")
sys.exit(subprocess.call([zig, "clang", "-resource-dir", lib] + sys.argv[3:]))
