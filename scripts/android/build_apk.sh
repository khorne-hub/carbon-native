#!/bin/sh
# nfsc-android. GPL-3.0-or-later (see COPYING).
# The app's APK: the launcher (android/launcher, libnfsc_launcher.so), SDL3's library and the NDK's libc++, then Gradle.
# The launcher's build also puts libadrenotools.so, libhook_impl.so and libmain_hook.so into jniLibs (a GPU driver of
# the player's own: android/launcher/CMakeLists.txt). The APK carries no game code. Run scripts/android/build_deps.sh
# first.
#
#   sh scripts/android/build_apk.sh            -> build/android/NFS-Carbon-<version>.apk (release)
#   KIND=debug sh scripts/android/build_apk.sh -> build/android/NFS-Carbon-<version>-debug.apk (debuggable)
#
# The version is android/version.properties. The APK is signed with your own key when Gradle finds a keystore.properties
# (storeFile, storePassword, keyAlias, keyPassword; storeFile relative to it): the Gradle property nfscSigning (for
# example in ~/.gradle/gradle.properties) or android/keystore.properties. Without one it is signed with your Android
# debug key. Either way it can't replace an installed APK signed with another key.
#
# Needs what scripts/android/env.sh lists, the Android SDK's platform 35 and a JDK 17 (JAVA_HOME; Android Studio's own,
# jbr, works).
set -e
. "$(dirname "$0")/env.sh"
O="$DEPS/out"
[ -f "$O/sdl3/lib/libSDL3.so" ] && [ -d "$O/vkh/include" ] || { echo "Run sh scripts/android/build_deps.sh first." >&2; exit 1; }
BUILD="$ROOT/build/android/launcher"
R=$(native_path "$ROOT")
# shellcheck disable=SC2086
"$CMAKE" -S "$R/android/launcher" -B "$(native_path "$BUILD")" $ANDROID_ARGS -DANDROID_STL=c++_shared -DCMAKE_BUILD_TYPE=Release \
    -DSDL3_DIR="$(native_path "$O/sdl3/lib/cmake/SDL3")" -DCMAKE_FIND_ROOT_PATH="$(native_path "$O/sdl3")" \
    -DVULKAN_HEADERS="$(native_path "$O/vkh/include")" -DCMAKE_C_FLAGS="-ffile-prefix-map=$R/=" -DCMAKE_CXX_FLAGS="-ffile-prefix-map=$R/="
"$CMAKE" --build "$(native_path "$BUILD")" --parallel "$JOBS"

LIBS="$ROOT/android/app/src/main/jniLibs/arm64-v8a"
mkdir -p "$LIBS"
"$STRIP" --strip-unneeded -o "$(native_path "$LIBS/libnfsc_launcher.so")" "$(native_path "$BUILD/libnfsc_launcher.so")"
"$STRIP" --strip-unneeded -o "$(native_path "$LIBS/libSDL3.so")" "$(native_path "$O/sdl3/lib/libSDL3.so")"
cp "$SYSROOT_LIB/libc++_shared.so" "$LIBS/"

[ -f "$ROOT/android/app/src/main/assets/builder/kit.zip" ] && [ -f "$LIBS/libzigcc.so" ] ||
    echo "Note: no builder kit (PGO=<profile> sh scripts/android/build_builder_kit.sh first): this APK can't build the game's code on the phone." >&2

KIND=${KIND:-release}
TASK=assembleRelease; [ "$KIND" = debug ] && TASK=assembleDebug
VERSION=$(sed -n 's/^versionName=//p' "$ROOT/android/version.properties" | tr -d '\r')
cd "$ROOT/android"
ANDROID_HOME=$(native_path "$SDK"); export ANDROID_HOME   # (Gradle's SDK, without a local.properties)
sh ./gradlew "$TASK" -q
SUFFIX=; [ "$KIND" = debug ] && SUFFIX=-debug
mkdir -p "$ROOT/build/android"
cp "app/build/outputs/apk/$KIND/app-$KIND.apk" "$ROOT/build/android/NFS-Carbon-$VERSION$SUFFIX.apk"
ls -l "$ROOT/build/android/NFS-Carbon-$VERSION$SUFFIX.apk"
