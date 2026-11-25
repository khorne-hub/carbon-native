#!/bin/sh
# nfsc-android. GPL-3.0-or-later (see COPYING).
# For developers: libspeedbreaker.so (the runtime with the game's code) for Android on a PC, from the game's code you
# recompiled from your own disc (ppc-carbon/: README.md of SpeedBreaker: Carbon, "Building from source", steps 1 and 2).
# Players don't need this: the app builds it on the phone.
#
#   sh scripts/android/build_game_lib.sh [ppc dir] [-D...]   -> build/android/libspeedbreaker.so (debug info stripped)
#
# Run scripts/android/build_deps.sh first. Extra -D options go to CMake (for example -DSB_PGO=<profile.profdata>).
set -e
. "$(dirname "$0")/env.sh"
O="$DEPS/out"
for d in sdl3 vkh glslang ffmpeg-xma; do
    [ -f "$O/$d/.built" ] || { echo "No $d in $O: run sh scripts/android/build_deps.sh first." >&2; exit 1; }
done
PPC=${1:-$ROOT/ppc-carbon}
case "$PPC" in -D*) PPC=$ROOT/ppc-carbon;; *) [ $# -gt 0 ] && shift;; esac
[ -d "$PPC" ] || { echo "No recompiled game code in $PPC (SpeedBreaker: Carbon's README, Building from source)." >&2; exit 1; }
BUILD="$ROOT/build/android/runtime"
R=$(native_path "$ROOT")
# shellcheck disable=SC2086
"$CMAKE" -S "$R" -B "$(native_path "$BUILD")" $ANDROID_ARGS -DANDROID_STL=c++_shared -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
    -DCMAKE_BUILD_TYPE=Release -DSB_GAME=carbon -DPython3_EXECUTABLE="$(native_path "$(command -v "$PYTHON")")" \
    -DSB_PPC_DIR="$(native_path "$PPC")" -DSDL3_DIR="$(native_path "$O/sdl3/lib/cmake/SDL3")" \
    -Dglslang_DIR="$(native_path "$O/glslang/lib/cmake/glslang")" -DFFMPEG_XMA="$(native_path "$O/ffmpeg-xma")" \
    -DVulkan_INCLUDE_DIR="$(native_path "$O/vkh/include")" -DVulkan_LIBRARY="$(native_path "$SYSROOT_LIB/28/libvulkan.so")" \
    -DCMAKE_FIND_ROOT_PATH="$(native_path "$O/sdl3");$(native_path "$O/glslang");$(native_path "$O/vkh")" "$@"
"$CMAKE" --build "$(native_path "$BUILD")" --target SpeedBreaker --parallel "$JOBS"
"$STRIP" --strip-debug -o "$(native_path "$ROOT/build/android/libspeedbreaker.so")" "$(native_path "$BUILD/runtime/libspeedbreaker.so")"
ls -l "$ROOT/build/android/libspeedbreaker.so"
