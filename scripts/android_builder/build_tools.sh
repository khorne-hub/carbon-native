#!/bin/bash
# The on-phone builder's programs for the APK (android/builder): libzigcc.so and libxenonrecomp.so, arm64.
#   NDK=<Android NDK r27> [CMAKE=cmake] [NINJA=ninja] build_tools.sh <build dir> <tools/XenonRecomp of a checkout>
# Writes <build dir>/out/libzigcc.so and libxenonrecomp.so (stripped).
set -eo pipefail
B=$1; XR=$2
[ -n "$NDK" ] && [ -n "$B" ] && [ -d "$XR" ] || { sed -n 2,4p "$0"; exit 1; }
HERE=$(cd "$(dirname "$0")" && pwd)
CMAKE=${CMAKE:-cmake}; NINJA=${NINJA:-ninja}
STRIP=$(ls -d "$NDK"/toolchains/llvm/prebuilt/*/bin | head -1)/llvm-strip
"$CMAKE" -Wno-deprecated -S "$HERE/../../android/builder" -B "$B" -G Ninja -DCMAKE_MAKE_PROGRAM="$NINJA" \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-28 \
    -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release -DXENONRECOMP_DIR="$XR" "-DCMAKE_CXX_FLAGS=-include cstdlib"
"$CMAKE" --build "$B" --parallel "${JOBS:-8}"
for t in libzigcc.so libxenonrecomp.so; do "$STRIP" --strip-unneeded "$B/out/$t"; done
ls -la "$B/out"
