#!/bin/sh
# nfsc-android. GPL-3.0-or-later (see COPYING).
# The Android (arm64-v8a, Android 9 and later) libraries the runtime and the app are built with, from their releases,
# each checked by its SHA-256, into build/android/deps/out:
#   sdl3        SDL 3.4.18 (shared: libSDL3.so goes into the APK)
#   vkh         Vulkan-Headers 1.4.357.0
#   glslang     glslang 16.6.0 (static, without its optimizer)
#   ffmpeg      FFmpeg 7.1.1, XMA1/XMA2/WMA Pro decoders only, with patches/ffmpeg (scripts/build_ffmpeg_xma.sh)
#
#   sh scripts/android/build_deps.sh [sdl3] [vkh] [glslang] [ffmpeg]     (no arguments: all of them, once)
#
# Needs what scripts/android/env.sh lists, curl, tar, patch and make; FFmpeg's configure also needs a C compiler for
# this computer (cc, or HOST_CC: on Windows, a MinGW clang or gcc).
set -e
. "$(dirname "$0")/env.sh"
DL="$DEPS/dl"; OUT="$DEPS/out"; WORK="$DEPS/build"
mkdir -p "$DL" "$OUT" "$WORK"
WHAT=${*:-sdl3 vkh glslang ffmpeg}
for w in $WHAT; do case $w in
sdl3)
    [ -f "$OUT/sdl3/.built" ] && { echo "SDL3: already built"; continue; }
    fetch https://github.com/libsdl-org/SDL/releases/download/release-3.4.18/SDL3-3.4.18.tar.gz \
        9c75cf16330322c217dedd2e0609f1124f1b54b8633e763467b4684d0f4334a3 "$DL/SDL3-3.4.18.tar.gz"
    rm -rf "$WORK/SDL3-3.4.18"; tar -xzf "$DL/SDL3-3.4.18.tar.gz" -C "$WORK"
    S=$(native_path "$WORK/SDL3-3.4.18")
    # shellcheck disable=SC2086
    "$CMAKE" -S "$S" -B "$(native_path "$WORK/sdl3")" $ANDROID_ARGS -DCMAKE_BUILD_TYPE=Release -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
        -DCMAKE_INSTALL_PREFIX="$(native_path "$OUT/sdl3")" -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF \
        -DSDL_EXAMPLES=OFF -DCMAKE_C_FLAGS="-ffile-prefix-map=$S/=SDL3/" -DCMAKE_SHARED_LINKER_FLAGS=-Wl,-z,max-page-size=16384
    "$CMAKE" --build "$(native_path "$WORK/sdl3")" --target install --parallel "$JOBS"
    touch "$OUT/sdl3/.built"; echo "SDL3: $OUT/sdl3";;
vkh)
    [ -f "$OUT/vkh/.built" ] && { echo "Vulkan-Headers: already built"; continue; }
    fetch https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/vulkan-sdk-1.4.357.0.tar.gz \
        e87dce08116151f6b6d7de6b6faf41498e87e6cf848ff16fa3bd5402190ad4a3 "$DL/Vulkan-Headers-1.4.357.0.tar.gz"
    tar -xzf "$DL/Vulkan-Headers-1.4.357.0.tar.gz" -C "$WORK"
    # shellcheck disable=SC2086
    "$CMAKE" -S "$(native_path "$WORK/Vulkan-Headers-vulkan-sdk-1.4.357.0")" -B "$(native_path "$WORK/vkh")" $ANDROID_ARGS \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$(native_path "$OUT/vkh")" -DVULKAN_HEADERS_ENABLE_MODULE=OFF
    "$CMAKE" --install "$(native_path "$WORK/vkh")"
    touch "$OUT/vkh/.built"; echo "Vulkan-Headers: $OUT/vkh";;
glslang)
    [ -f "$OUT/glslang/.built" ] && { echo "glslang: already built"; continue; }
    fetch https://github.com/KhronosGroup/glslang/archive/refs/tags/16.6.0.tar.gz \
        9c09b901149c729df745057dafa815278aaa101b84d2b6e14f16a42de52f97f2 "$DL/glslang-16.6.0.tar.gz"
    tar -xzf "$DL/glslang-16.6.0.tar.gz" -C "$WORK"
    # shellcheck disable=SC2086
    "$CMAKE" -S "$(native_path "$WORK/glslang-16.6.0")" -B "$(native_path "$WORK/glslang")" $ANDROID_ARGS -DANDROID_STL=c++_static \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$(native_path "$OUT/glslang")" -DENABLE_OPT=OFF -DGLSLANG_TESTS=OFF \
        -DGLSLANG_ENABLE_INSTALL=ON -DENABLE_GLSLANG_BINARIES=OFF -DBUILD_SHARED_LIBS=OFF -DBUILD_EXTERNAL=OFF
    "$CMAKE" --build "$(native_path "$WORK/glslang")" --parallel "$JOBS"
    "$CMAKE" --install "$(native_path "$WORK/glslang")"
    touch "$OUT/glslang/.built"; echo "glslang: $OUT/glslang";;
ffmpeg)
    [ -f "$OUT/ffmpeg-xma/.built" ] && { echo "FFmpeg-XMA: already built"; continue; }
    fetch https://ffmpeg.org/releases/ffmpeg-7.1.1.tar.xz \
        733984395e0dbbe5c046abda2dc49a5544e7e0e1e2366bba849222ae9e3a03b1 "$DL/ffmpeg-7.1.1.tar.xz"
    HOST_CC=${HOST_CC:-cc}
    command -v "$HOST_CC" >/dev/null 2>&1 || { echo "FFmpeg's configure needs a C compiler for this computer: set HOST_CC" >&2; exit 1; }
    # The tools by name, found on PATH: configure writes its command line into the libraries (avutil and
    # avcodec_configuration()), and a full path would put this computer's folders (its user's name) into every
    # libspeedbreaker.so.
    HC=$(command -v "$HOST_CC")
    # (make: the NDK carries one, for Windows without it)
    NDKMAKE=$(ls -d "$NDK"/prebuilt/*/bin 2>/dev/null | head -n 1)
    PATH="$NDKBIN:$(unix_path "$(dirname "$HC")"):$PATH${NDKMAKE:+:$NDKMAKE}" bash "$ROOT/scripts/build_ffmpeg_xma.sh" "$DL/ffmpeg-7.1.1.tar.xz" "$OUT/ffmpeg-xma" \
        --enable-cross-compile --target-os=android --arch=aarch64 --cpu=armv8-a \
        --cc="clang$EXE" --cxx="clang++$EXE" --ar="llvm-ar$EXE" --nm="llvm-nm$EXE" --ranlib="llvm-ranlib$EXE" \
        --strip="llvm-strip$EXE" --extra-cflags="--target=aarch64-linux-android28 -O2" \
        --extra-ldflags="--target=aarch64-linux-android28" --host-cc="$(basename "$HC")"
    touch "$OUT/ffmpeg-xma/.built"; echo "FFmpeg-XMA: $OUT/ffmpeg-xma";;
*) echo "build_deps.sh: $w? (sdl3, vkh, glslang, ffmpeg)" >&2; exit 2;;
esac; done
