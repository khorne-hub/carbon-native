# Compiles XenonRecomp's output (../ppc, generated from the user's own XEX and
# never committed) into a static library. Regenerate ppc/ with:
#   tools/XenonRecomp/build/XenonRecomp/XenonRecomp config/nfsmw.toml tools/XenonRecomp/XenonUtils/ppc_context.h
# SB_GAME=carbon: ../ppc-carbon, from config/carbon/carbon.toml (XenonRecomp
# with patch 0009).
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
# Built from the top-level CMakeLists.txt.
if(SB_GAME STREQUAL "carbon")
    set(PPC_DIR ${ROOT}/ppc-carbon)
    set(PPC_CONFIG config/carbon/carbon.toml)
else()
    set(PPC_DIR ${ROOT}/ppc)
    set(PPC_CONFIG config/nfsmw.toml)
endif()
# Android (nfsc-android): the generated code may live outside the checkout
# (the PC tool's output for the player's own default.xex).
set(SB_PPC_DIR "" CACHE PATH "XenonRecomp's output, when not in ppc/ or ppc-carbon/")
if(SB_PPC_DIR)
    set(PPC_DIR ${SB_PPC_DIR})
endif()
file(GLOB PPC_SOURCES ${PPC_DIR}/*.cpp)
if(NOT PPC_SOURCES)
    message(FATAL_ERROR "No generated sources in ${PPC_DIR}. Run XenonRecomp (${PPC_CONFIG}) first.")
endif()

add_library(NfsmwRecompLib STATIC ${PPC_SOURCES})
target_compile_features(NfsmwRecompLib PUBLIC cxx_std_20)
target_include_directories(NfsmwRecompLib PUBLIC
    ${PPC_DIR}
    ${ROOT}/tools/XenonRecomp/XenonUtils
    ${ROOT}/tools/XenonRecomp/thirdparty/simde)
target_compile_options(NfsmwRecompLib PRIVATE
    -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable
    -fno-strict-aliasing)
if(SB_MSVC_FRONTEND)
    # clang-cl has no -include: /FI, in the same order. The third, on
    # Windows only, aligns the guest's jmp_bufs for the CRT's setjmp
    # (runtime/platform/win32/guest_setjmp.h).
    target_compile_options(NfsmwRecompLib PRIVATE
        "/FI${ROOT}/runtime/cpu/indirect.h"
        "/FI${ROOT}/runtime/cpu/guest_time.h"
        "/FI${ROOT}/runtime/platform/win32/guest_setjmp.h")
else()
    target_compile_options(NfsmwRecompLib PRIVATE
        # Checked indirect calls (runtime/cpu/indirect.cpp). SHELL: keeps each
        # -include with its file (CMake drops a repeated plain -include).
        "SHELL:-include \"${ROOT}/runtime/cpu/indirect.h\""
        # mftb reads the game's clock, which stands still while it's suspended.
        "SHELL:-include \"${ROOT}/runtime/cpu/guest_time.h\"")
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    if(SB_MSVC_FRONTEND)
        target_compile_options(NfsmwRecompLib PRIVATE /clang:-march=x86-64-v3)
    else()
        target_compile_options(NfsmwRecompLib PRIVATE -march=x86-64-v3)
    endif()
endif()
if(IOS)
    target_compile_options(NfsmwRecompLib PRIVATE -mcpu=apple-a15)
endif()
# The recompiled code's optimization level (the build type's by default: -O3
# in Release). SB_RECOMP_OPT=-O2/-Os: smaller code for a game whose threads
# stall on instruction fetch.
set(SB_RECOMP_OPT "" CACHE STRING "Optimization flag for the recompiled code only (empty: the build type's)")
if(SB_RECOMP_OPT)
    target_compile_options(NfsmwRecompLib PRIVATE ${SB_RECOMP_OPT})
endif()
# Android: the recompiled code with Zig 0.13.0's clang (SB_RECOMP_ZIG = its zig program) instead of the NDK's: the
# compiler the app's on-phone builder runs (scripts/android_builder, BuilderService.java), so a library built here
# has the code a player's phone builds (the NDK's clang 18.0.1 and Zig's 18.1.6 pick other instructions in a few
# hundred functions). The release's library is built with it.
set(SB_RECOMP_ZIG "" CACHE FILEPATH "Zig 0.13.0's zig program: the recompiled code compiled with its clang, as the phone's builder")
if(SB_RECOMP_ZIG)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set_target_properties(NfsmwRecompLib PROPERTIES CXX_COMPILER_LAUNCHER
        "${Python3_EXECUTABLE};-I;${ROOT}/scripts/android_builder/zig_launcher.py;${SB_RECOMP_ZIG}")
    message(STATUS "Recompiled code: Zig's clang (${SB_RECOMP_ZIG}), as the phone's builder")
endif()
# Profile-guided optimization (SB_PGO, ../CMakeLists.txt); a new profile rebuilds the code.
if(SB_PGO_COMPILE)
    target_compile_options(NfsmwRecompLib PRIVATE ${SB_PGO_COMPILE})
    if(SB_PGO_DEPENDS)
        set_property(SOURCE ${PPC_SOURCES} APPEND PROPERTY OBJECT_DEPENDS ${SB_PGO_DEPENDS})
    endif()
endif()

# The hottest recompiled functions (config/carbon/hot_functions.txt, from
# simpleperf on a Moto g06 and an Anbernic RG406V: the game's render, main and
# sound threads in free roam and races) are linked together, at the start of
# the code, in that order (lld --symbol-ordering-file, every function is its
# own section): ~70 000 functions over ~40 MB scatter the hot ones over
# thousands of pages, and the phones' instruction TLBs and caches miss on them.
# Only the layout changes. Measured on the Anbernic (counters, ABAB): the
# render thread's instruction TLB walks -34 %, its instruction cache refills
# +11 %, the same cycles: off by default.
set(SB_HOT_LIST ${ROOT}/config/carbon/hot_functions.txt)
option(SB_HOT_ORDER "Link the hottest recompiled functions together" OFF)
set(SB_HOT_ORDER_FILE "" CACHE INTERNAL "lld symbol ordering file for SpeedBreaker")
if(SB_HOT_ORDER AND SB_GAME STREQUAL "carbon" AND EXISTS ${SB_HOT_LIST} AND NOT SB_MSVC_FRONTEND AND NOT APPLE)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${SB_HOT_LIST})
    file(STRINGS ${SB_HOT_LIST} _sb_hot_lines)
    # The save/restore helpers every function calls, then the list: the rewritten body (fast registers), the
    # recompiled one.
    set(_sb_order "")
    foreach(kind savegprlr restgprlr savefpr restfpr)
        foreach(n RANGE 14 31)
            string(APPEND _sb_order "__imp____${kind}_${n}\n")
        endforeach()
    endforeach()
    foreach(line ${_sb_hot_lines})
        if(line MATCHES "^(sub_[0-9A-F]+)")
            string(APPEND _sb_order "__fast__${CMAKE_MATCH_1}\n__imp__${CMAKE_MATCH_1}\n")
        endif()
    endforeach()
    file(WRITE ${CMAKE_BINARY_DIR}/hot_order.txt "${_sb_order}")
    set(SB_HOT_ORDER_FILE ${CMAKE_BINARY_DIR}/hot_order.txt CACHE INTERNAL "lld symbol ordering file for SpeedBreaker")
    message(STATUS "Hot recompiled functions linked together (${SB_HOT_LIST})")
endif()

# Fast registers (scripts/fast_regs.py): the hot functions listed in
# config/carbon/hot_functions.txt, rewritten from the generated code at build
# time with the guest registers as C++ locals (synced with the PPCContext only
# at calls and returns) and plain guest loads/stores where that is safe. Each
# is a weak sub_X linked into SpeedBreaker as an object, ahead of this
# library, so it takes over the recompiler's own weak alias (the runtime's
# hooks, strong, still win). NFSMW_FAST_REGS=0 runs the recompiled ones.
# Measured (RECOMP notes): no gain on these phones, where LLVM already keeps
# most of ctx in registers between guest accesses (ctx is __restrict); off by
# default, kept for tests.
option(SB_FAST_REGS "Rewrite the hot recompiled functions with the guest registers as locals" OFF)
set(SB_FAST_REGS_LIST ${SB_HOT_LIST})
if(SB_FAST_REGS AND SB_GAME STREQUAL "carbon" AND EXISTS ${SB_FAST_REGS_LIST})
    find_package(Python3 COMPONENTS Interpreter)
    if(NOT Python3_Interpreter_FOUND)
        message(WARNING "SB_FAST_REGS: no Python 3, the hot functions stay as recompiled")
    else()
        set(SB_FAST_DIR ${CMAKE_CURRENT_BINARY_DIR}/fast_regs)
        set(SB_FAST_FILES 32)
        set(SB_FAST_SOURCES "")
        math(EXPR _sb_fast_last "${SB_FAST_FILES} - 1")
        foreach(i RANGE ${_sb_fast_last})
            list(APPEND SB_FAST_SOURCES ${SB_FAST_DIR}/ppc_fast.${i}.cpp)
        endforeach()
        add_custom_command(OUTPUT ${SB_FAST_SOURCES}
            COMMAND Python3::Interpreter -I ${ROOT}/scripts/fast_regs.py --ppc ${PPC_DIR} --list ${SB_FAST_REGS_LIST}
                --config ${ROOT}/${PPC_CONFIG} --out ${SB_FAST_DIR} --files ${SB_FAST_FILES} --report ${SB_FAST_DIR}/report.txt
            DEPENDS ${ROOT}/scripts/fast_regs.py ${SB_FAST_REGS_LIST} ${ROOT}/${PPC_CONFIG} ${PPC_DIR}/ppc_func_mapping.cpp
            COMMENT "Fast registers: rewriting the hot recompiled functions"
            VERBATIM)
        add_library(NfsmwRecompFast OBJECT ${SB_FAST_SOURCES})
        target_compile_features(NfsmwRecompFast PUBLIC cxx_std_20)
        target_include_directories(NfsmwRecompFast PRIVATE
            ${PPC_DIR}
            ${ROOT}/tools/XenonRecomp/XenonUtils
            ${ROOT}/tools/XenonRecomp/thirdparty/simde)
        # The recompiled code's options, and no stack protector: the vector
        # registers as locals are arrays, which would give every function
        # with one a canary check.
        get_target_property(_sb_ppc_options NfsmwRecompLib COMPILE_OPTIONS)
        target_compile_options(NfsmwRecompFast PRIVATE ${_sb_ppc_options} -fno-stack-protector)
        message(STATUS "Fast registers: on (${SB_FAST_REGS_LIST})")
    endif()
endif()

# The European (PAL, Spanish) release's code (../ppc-pal-es: XenonRecomp with
# config/pal-es/nfsmw.toml on that disc's default.xex, then
# scripts/region_ppc.py ppc-pal-es pal_es), linked beside the USA's under
# namespace pal_es; the runtime picks one at startup (runtime/region/region.h).
# SB_PAL_ES: AUTO (when ppc-pal-es/ is there), ON (required) or OFF.
set(SB_PAL_ES AUTO CACHE STRING "Link the PAL (Spanish) release's recompiled code: AUTO, ON or OFF")
# Most Wanted's PAL release only: a Carbon build (SB_GAME=carbon) never links
# it, whatever SB_PAL_ES says (its PAL Collector's Edition is not supported).
if(SB_GAME STREQUAL "carbon")
    if(SB_PAL_ES STREQUAL "ON")
        message(FATAL_ERROR "SB_PAL_ES=ON: the PAL (Spanish) release is Most Wanted's; a Carbon build has none")
    endif()
    set(PPC_PAL_ES_SOURCES "")
else()
    file(GLOB PPC_PAL_ES_SOURCES ${ROOT}/ppc-pal-es/*.cpp)
endif()
if(SB_PAL_ES STREQUAL "ON" AND NOT PPC_PAL_ES_SOURCES)
    message(FATAL_ERROR "SB_PAL_ES=ON, but ppc-pal-es/ has no generated sources")
endif()
if(PPC_PAL_ES_SOURCES AND NOT SB_PAL_ES STREQUAL "OFF")
    file(READ ${ROOT}/ppc-pal-es/ppc_recomp_shared.h _sb_pal_head LIMIT 64)
    if(NOT _sb_pal_head MATCHES "^// Namespaced by scripts/region_ppc.py: pal_es")
        message(FATAL_ERROR "ppc-pal-es/ isn't namespaced: run python3 scripts/region_ppc.py ppc-pal-es pal_es")
    endif()
    add_library(NfsmwRecompPalEsLib STATIC ${PPC_PAL_ES_SOURCES})
    target_compile_features(NfsmwRecompPalEsLib PUBLIC cxx_std_20)
    target_include_directories(NfsmwRecompPalEsLib PRIVATE
        ${ROOT}/ppc-pal-es
        ${ROOT}/tools/XenonRecomp/XenonUtils
        ${ROOT}/tools/XenonRecomp/thirdparty/simde)
    get_target_property(_sb_ppc_options NfsmwRecompLib COMPILE_OPTIONS)
    target_compile_options(NfsmwRecompPalEsLib PRIVATE ${_sb_ppc_options})
    set(SB_HAVE_PAL_ES ON CACHE INTERNAL "ppc-pal-es is linked")
    message(STATUS "PAL (Spanish) release: linked (ppc-pal-es/)")
else()
    set(SB_HAVE_PAL_ES OFF CACHE INTERNAL "ppc-pal-es is linked")
    message(STATUS "PAL (Spanish) release: not linked (no ppc-pal-es/, or SB_PAL_ES=OFF)")
endif()
