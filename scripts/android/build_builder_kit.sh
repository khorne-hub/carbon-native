#!/bin/sh
# nfsc-android. GPL-3.0-or-later (see COPYING).
# The on-phone builder's part of the APK (scripts/android_builder, BuilderService.java): its two programs
# (libzigcc.so and libxenonrecomp.so, into jniLibs) and its kit (android/app/src/main/assets/builder/kit.zip and kit.id:
# the runtime compiled with the release's PGO profile, the NDK's pieces of the link, the headers the game's recompiled
# code includes, XenonRecomp's config). No game is needed: the runtime is configured with a stub in place of the
# recompiled code, and only the runtime is built. Run it before build_apk.sh, after build_deps.sh and
# scripts/setup_tools.sh (tools/XenonRecomp).
#
#   PGO=<the release's profile, carbon.profdata> sh scripts/android/build_builder_kit.sh
#
# The library a phone then builds has the same code as one built here with build_game_lib.sh and
# -DSB_PGO=<the same profile> -DSB_RECOMP_ZIG=<Zig 0.13.0's zig program>.
set -e
. "$(dirname "$0")/env.sh"
O="$DEPS/out"
for d in sdl3 vkh glslang ffmpeg-xma; do
    [ -f "$O/$d/.built" ] || { echo "No $d in $O: run sh scripts/android/build_deps.sh first." >&2; exit 1; }
done
[ -n "${PGO:-}" ] && [ -f "$PGO" ] || { echo "Set PGO to the release's profile (.profdata): the phones build with it." >&2; exit 1; }
XR="$ROOT/tools/XenonRecomp"
[ -f "$XR/XenonUtils/ppc_context.h" ] || { echo "No tools/XenonRecomp: run sh scripts/setup_tools.sh first." >&2; exit 1; }
B="$ROOT/build/android"
R=$(native_path "$ROOT")
K="$ROOT/scripts/android_builder"

# 1. the builder's programs
NDK=$(native_path "$NDK") CMAKE="$CMAKE" NINJA="$NINJA" JOBS="$JOBS" \
    sh "$K/build_tools.sh" "$(native_path "$B/builder-tools")" "$(native_path "$XR")"
LIBS="$ROOT/android/app/src/main/jniLibs/arm64-v8a"
mkdir -p "$LIBS"
cp "$B/builder-tools/out/libzigcc.so" "$B/builder-tools/out/libxenonrecomp.so" "$LIBS/"

# 2. the runtime, configured with a stub for the game's code, and the kit from it
"$PYTHON" -I "$K/make_kit.py" --stub-ppc "$(native_path "$B/stubppc")" --xenonrecomp "$(native_path "$XR")"
# shellcheck disable=SC2086
"$CMAKE" -S "$R" -B "$(native_path "$B/kit-runtime")" $ANDROID_ARGS -DANDROID_STL=c++_shared \
    -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON -DCMAKE_BUILD_TYPE=Release -DSB_GAME=carbon \
    -DPython3_EXECUTABLE="$(native_path "$(command -v "$PYTHON")")" -DSB_PPC_DIR="$(native_path "$B/stubppc")" \
    -DSDL3_DIR="$(native_path "$O/sdl3/lib/cmake/SDL3")" -Dglslang_DIR="$(native_path "$O/glslang/lib/cmake/glslang")" \
    -DFFMPEG_XMA="$(native_path "$O/ffmpeg-xma")" -DVulkan_INCLUDE_DIR="$(native_path "$O/vkh/include")" \
    -DVulkan_LIBRARY="$(native_path "$SYSROOT_LIB/28/libvulkan.so")" \
    -DCMAKE_FIND_ROOT_PATH="$(native_path "$O/sdl3");$(native_path "$O/glslang");$(native_path "$O/vkh")" \
    -DSB_PGO="$(native_path "$PGO")"
"$PYTHON" -I "$K/make_kit.py" --build "$(native_path "$B/kit-runtime")" --build-inputs --cmake "$CMAKE" --jobs "$JOBS" \
    --ndk "$(native_path "$NDK")" --checkout "$R" --xenonrecomp "$(native_path "$XR")" --headers "$(native_path "$K/kit_headers.txt")" \
    --out "$(native_path "$B/kit")" --zip "$(native_path "$B/kit.zip")"
A="$ROOT/android/app/src/main/assets/builder"
mkdir -p "$A"
cp "$B/kit.zip" "$A/kit.zip"
cp "$B/kit/ID" "$A/kit.id"
echo "builder kit $(cat "$A/kit.id"): $A (and libzigcc.so, libxenonrecomp.so in $LIBS)"
