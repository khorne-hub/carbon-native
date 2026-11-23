# nfsc-android: the launcher (libnfsc_launcher.so). GPL-3.0-or-later (see COPYING).
cmake_minimum_required(VERSION 3.20)
project(NfscLauncher C)
find_package(SDL3 REQUIRED CONFIG)
add_library(nfsc_launcher SHARED launcher.c)
target_include_directories(nfsc_launcher PRIVATE ${VULKAN_HEADERS})
target_link_libraries(nfsc_launcher PRIVATE SDL3::SDL3 dl log)
target_link_options(nfsc_launcher PRIVATE -Wl,-z,max-page-size=16384)
