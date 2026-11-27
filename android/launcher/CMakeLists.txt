# nfsc-android: the launcher (libnfsc_launcher.so). GPL-3.0-or-later (see COPYING).
cmake_minimum_required(VERSION 3.20)
project(NfscLauncher C)
find_package(SDL3 REQUIRED CONFIG)
add_library(nfsc_launcher SHARED launcher.c)
target_include_directories(nfsc_launcher PRIVATE ${VULKAN_HEADERS})
target_link_libraries(nfsc_launcher PRIVATE SDL3::SDL3 dl log)
target_link_options(nfsc_launcher PRIVATE -Wl,-z,max-page-size=16384)

# A GPU driver of the player's own (Settings > Graphics > GPU driver; runtime/video/gpu_driver.h): libadrenotools,
# BSD-2-Clause, the copy the MH ports vendor (github.com/bylaws/libadrenotools at 8fae8ce, its linkernsbypass at
# aa39758; android/thirdparty/libadrenotools, unmodified). libadrenotools.so (with linkernsbypass inside) and the two
# hooks a custom driver needs, libhook_impl.so and libmain_hook.so, go into the APK beside this library: the runtime
# opens libadrenotools.so only when a driver of one's own is chosen, and the hooks are opened from the app's
# nativeLibraryDir. Each is copied, stripped, into the app's jniLibs when it is built (NFSC_JNILIBS), as
# scripts/android/build_apk.sh does with the launcher.
set(BUILD_SHARED_LIBS ON)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../thirdparty/libadrenotools adrenotools)
unset(BUILD_SHARED_LIBS)
set(NFSC_JNILIBS ${CMAKE_CURRENT_SOURCE_DIR}/../app/src/main/jniLibs/arm64-v8a CACHE PATH "The app's jniLibs for arm64-v8a")
set(nfsc_driver_copies)
foreach(lib adrenotools hook_impl main_hook)
  target_link_options(${lib} PRIVATE -Wl,-z,max-page-size=16384)
  list(APPEND nfsc_driver_copies COMMAND ${CMAKE_STRIP} --strip-unneeded -o ${NFSC_JNILIBS}/lib${lib}.so $<TARGET_FILE:${lib}>)
endforeach()
add_custom_target(nfsc_driver_jnilibs ALL
  COMMAND ${CMAKE_COMMAND} -E make_directory ${NFSC_JNILIBS}
  ${nfsc_driver_copies}
  DEPENDS adrenotools hook_impl main_hook
  COMMENT "libadrenotools.so, libhook_impl.so, libmain_hook.so -> ${NFSC_JNILIBS}"
  VERBATIM)
# (file_redirect_hook and gsl_alloc_hook serve the Adreno-only features, never asked for here: not built.)
set_target_properties(file_redirect_hook gsl_alloc_hook PROPERTIES EXCLUDE_FROM_ALL ON)
