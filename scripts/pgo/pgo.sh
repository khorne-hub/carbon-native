#!/bin/bash
# SpeedBreaker. GPL-3.0-or-later (see COPYING).
#
# Profile-guided optimization of the Android build (CMakeLists.txt, SB_PGO):
#   1. An instrumented build: configure a build folder of its own with -DSB_PGO=generate.
#   2. pgo.sh env > env.txt; adb push it and the instrumented libspeedbreaker.so to the app's files/ folder and play
#      what the profile should hold (free roam, races, menus): the library writes files/pgo.profraw every
#      NFSMW_PGO_EVERY seconds (runtime/cpu/pgo.cpp). One file per run: pull it before starting the next one.
#   3. pgo.sh pull <adb device> <run.profraw>
#   4. pgo.sh merge <profile.profdata> <run.profraw>...   (weights: <w>,<run.profraw>)
#   5. Build with -DSB_PGO=<profile.profdata>; the normal build (SB_PGO empty) needs none.
# The profile is made from the game's own code: it stays with the build, never in the repository. After the
# game's code or the runtime change, the functions whose code changed lose their profile (built as without one);
# make a new profile from time to time.
set -e
P=com.nfsc.native
X=/sdcard/Android/data/$P/files
llvm_profdata() {
    local ndk=${ANDROID_NDK_ROOT:-${ANDROID_NDK_HOME:-}}
    if [ -z "$ndk" ]; then
        local sdk=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$LOCALAPPDATA/Android/Sdk}}
        ndk=$(ls -d "$sdk"/ndk/* 2>/dev/null | sort -V | tail -1)
    fi
    local t=$(ls "$ndk"/toolchains/llvm/prebuilt/*/bin/llvm-profdata* 2>/dev/null | head -1)
    [ -n "$t" ] || t=$(command -v llvm-profdata) || { echo "no llvm-profdata (set ANDROID_NDK_ROOT)" >&2; exit 1; }
    "$t" "$@"
}
case "$1" in
    env)
        echo "NFSMW_PGO_FILE=$X/pgo.profraw"
        echo "NFSMW_PGO_EVERY=${NFSMW_PGO_EVERY:-20}";;
    pull)
        [ $# -eq 3 ] || { echo "pgo.sh pull <adb device> <run.profraw>" >&2; exit 2; }
        MSYS_NO_PATHCONV=1 adb -s "$2" pull "$X/pgo.profraw" "$3"
        llvm_profdata show "$3" | grep -E "Total functions|Maximum function count";;
    merge)
        [ $# -ge 3 ] || { echo "pgo.sh merge <profile.profdata> <run.profraw>..." >&2; exit 2; }
        out=$2; shift 2
        args=()
        for f in "$@"; do
            case "$f" in *,*) args+=("--weighted-input=$f");; *) args+=("$f");; esac
        done
        llvm_profdata merge -o "$out" "${args[@]}"
        llvm_profdata show "$out" | grep -E "Total functions|Maximum function count";;
    *)
        sed -n '3,14p' "$0"; exit 2;;
esac
