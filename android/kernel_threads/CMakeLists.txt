# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.25)
project(pokopia_kernel_threads LANGUAGES CXX)
if(WIN32)
  message(FATAL_ERROR "Use the existing runtime kernel_threads/kernel_sync tests for the Windows backend")
endif()
if(ANDROID AND NOT ANDROID_ABI STREQUAL "arm64-v8a")
  message(FATAL_ERROR "This NDK proof targets arm64-v8a")
endif()
add_subdirectory(../core runtime-core)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_program(NX_GUEST_CLANG NAMES clang REQUIRED NO_CMAKE_FIND_ROOT_PATH)
set(NX_PYTHON "${Python3_EXECUTABLE}" CACHE FILEPATH "Host lifter Python")
include(../../recomp/cmake/NxRecomp.cmake)
set(guest "${CMAKE_CURRENT_BINARY_DIR}/thread_guest.elf")
add_custom_command(
  OUTPUT "${guest}"
  COMMAND "${NX_GUEST_CLANG}" --target=aarch64-none-elf -nostdlib -fuse-ld=lld
          -Wl,--image-base=0x20000 -Wl,-Ttext=0x30000 -Wl,-e,test_main -Wl,--build-id=none
          "${CMAKE_CURRENT_SOURCE_DIR}/thread_guest.S" -o "${guest}"
  DEPENDS thread_guest.S VERBATIM)
nxrecomp_add_module(thread_guest INPUT "${guest}" KIND static_elf NAME threads SHARDS 1 JOBS 1)

set(image "${CMAKE_CURRENT_BINARY_DIR}/guest_image.h")
add_custom_command(OUTPUT "${image}"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../core/embed_file.py" "${guest}" "${image}"
  DEPENDS "${guest}" ../core/embed_file.py VERBATIM)
add_executable(pokopia_kernel_threads thread_probe.cpp fixture_support.cpp "${image}")
target_include_directories(pokopia_kernel_threads PRIVATE ../../runtime/src/kernel "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(pokopia_kernel_threads PRIVATE thread_guest nxrt_android_core)
target_compile_features(pokopia_kernel_threads PRIVATE cxx_std_20)
target_compile_options(pokopia_kernel_threads PRIVATE -Wall -Wextra -Werror)
enable_testing()
add_test(NAME kernel_threads_posix COMMAND pokopia_kernel_threads)
set_tests_properties(kernel_threads_posix PROPERTIES TIMEOUT 30)
