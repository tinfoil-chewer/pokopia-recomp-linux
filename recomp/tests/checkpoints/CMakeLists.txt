# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.25)
project(nxrecomp_checkpoints LANGUAGES CXX)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_program(NX_GUEST_CLANG NAMES clang REQUIRED NO_CMAKE_FIND_ROOT_PATH)
set(NX_PYTHON "${Python3_EXECUTABLE}" CACHE FILEPATH "Host Python with nxrecomp requirements")
include(../../cmake/NxRecomp.cmake)

set(guest "${CMAKE_CURRENT_BINARY_DIR}/loops.elf")
add_custom_command(
  OUTPUT "${guest}"
  COMMAND "${NX_GUEST_CLANG}" --target=aarch64-none-elf -nostdlib -fuse-ld=lld
          -Wl,--image-base=0 -Wl,-Ttext=0x10000 -Wl,-e,spin -Wl,--build-id=none
          "${CMAKE_CURRENT_SOURCE_DIR}/loops.S" -o "${guest}"
  DEPENDS loops.S VERBATIM)
nxrecomp_add_module(checkpoint_cpu INPUT "${guest}" KIND static_elf NAME loops
                   SHARDS 2 JOBS 2 GUEST_CHECKPOINTS)
nxrecomp_add_module(plain_cpu INPUT "${guest}" KIND static_elf NAME plain SHARDS 1 JOBS 1)

set(supplement "${CMAKE_CURRENT_BINARY_DIR}/supplement")
add_custom_command(
  OUTPUT "${supplement}/c_test.cpp" "${supplement}/module_supplement.cpp" "${supplement}/funcs.h"
  COMMAND "${NX_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/generate.py" "${supplement}"
  DEPENDS generate.py ${NX_LIFTER_SOURCES} VERBATIM)
add_library(checkpoint_supplement STATIC "${supplement}/c_test.cpp" "${supplement}/module_supplement.cpp")
target_include_directories(checkpoint_supplement PRIVATE "${supplement}" "${NXRECOMP_ROOT}/include")
target_compile_features(checkpoint_supplement PRIVATE cxx_std_20)
target_compile_options(checkpoint_supplement PRIVATE -O1 -fno-exceptions -fno-rtti -ffp-contract=off)
add_executable(checkpoint_runner runner.cpp)
target_link_libraries(checkpoint_runner PRIVATE checkpoint_cpu checkpoint_supplement)
target_compile_features(checkpoint_runner PRIVATE cxx_std_20)
find_package(Threads REQUIRED)
target_link_libraries(checkpoint_runner PRIVATE Threads::Threads)
enable_testing()
add_test(NAME checkpoints COMMAND checkpoint_runner)
set_tests_properties(checkpoints PROPERTIES TIMEOUT 20)
add_test(NAME checkpoint_emission COMMAND "${NX_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/verify.py"
         "${CMAKE_CURRENT_BINARY_DIR}")
