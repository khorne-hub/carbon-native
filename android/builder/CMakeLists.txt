# nfsc-android: the on-phone builder's two programs. GPL-3.0-or-later (see COPYING).
#
# Programs, named lib*.so so that they go into the APK's native library folder, the one place Android lets an app run
# a program from (BuilderService.java runs them):
#   libzigcc.so        toolrun.c (the MH ports' file): runs the Zig the builder downloads (its clang and its lld)
#   libxenonrecomp.so  XenonRecomp with SpeedBreaker's patches (tools/XenonRecomp of the checkout, scripts/setup_tools.sh):
#                      translates the player's own default.xex into C++ on the phone
# Neither holds anything of the game. scripts/android_builder/build_tools.sh builds them; build_apk copies them into
# jniLibs.
cmake_minimum_required(VERSION 3.20)
project(NfscBuilder C CXX)

set(XENONRECOMP_DIR "" CACHE PATH "tools/XenonRecomp of a checkout (with SpeedBreaker's patches)")
if(NOT EXISTS "${XENONRECOMP_DIR}/XenonRecomp/main.cpp")
    message(FATAL_ERROR "XENONRECOMP_DIR: no XenonRecomp at '${XENONRECOMP_DIR}' (scripts/setup_tools.sh makes it)")
endif()

add_executable(zigcc toolrun.c)
target_compile_definitions(zigcc PRIVATE TOOLRUN_ZIG)

# XenonRecomp's own tree (its tests stay out: not the top-level project); only XenonRecomp is built.
add_subdirectory(${XENONRECOMP_DIR} xenonrecomp EXCLUDE_FROM_ALL)
add_custom_target(builder_tools ALL DEPENDS zigcc XenonRecomp)

foreach(tool zigcc XenonRecomp)
    set_target_properties(${tool} PROPERTIES PREFIX "" OUTPUT_NAME lib${tool} SUFFIX ".so"
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out)
    target_link_options(${tool} PRIVATE -Wl,-z,max-page-size=16384)
endforeach()
set_target_properties(XenonRecomp PROPERTIES OUTPUT_NAME libxenonrecomp)
# One program, no libc++_shared.so beside it (the app's is there, but a program run by path doesn't look for it).
target_link_options(XenonRecomp PRIVATE -static-libstdc++)
