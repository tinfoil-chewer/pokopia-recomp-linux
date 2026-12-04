# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.25)
project(nxrecomp_portable LANGUAGES CXX)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_program(NX_GUEST_CLANG NAMES clang REQUIRED NO_CMAKE_FIND_ROOT_PATH)
set(NX_PYTHON "${Python3_EXECUTABLE}" CACHE FILEPATH "Host Python with nxrecomp requirements")
include(../../cmake/NxRecomp.cmake)

set(guest "${CMAKE_CURRENT_BINARY_DIR}/synthetic.elf")
add_custom_command(
  OUTPUT "${guest}"
  COMMAND "${NX_GUEST_CLANG}" --target=aarch64-none-elf -march=armv8.1-a
          -nostdlib -fuse-ld=lld -Wl,--image-base=0 -Wl,-Ttext=0x10000 -Wl,-e,test_main -Wl,--build-id=none
          "${CMAKE_CURRENT_SOURCE_DIR}/synthetic.S" -o "${guest}"
  DEPENDS synthetic.S
  VERBATIM)
nxrecomp_add_module(portable_cpu INPUT "${guest}" KIND static_elf NAME synthetic SHARDS 1 JOBS 1)

add_executable(portable_runner runner.cpp)
target_link_libraries(portable_runner PRIVATE portable_cpu)
enable_testing()
add_test(NAME portable_cpu COMMAND portable_runner)
