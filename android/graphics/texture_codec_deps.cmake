# SPDX-License-Identifier: GPL-3.0-or-later
include(FetchContent)
# Full reference decoders, not the Windows DLL / ISPC encoder pipeline.
FetchContent_Declare(android_astcenc
  URL https://codeload.github.com/ARM-software/astc-encoder/tar.gz/baff485b0ff36d2f95d28961605106502c653966
  DOWNLOAD_DIR "${NXRT_DEPS_DIR}"
  URL_HASH SHA256=eee2fbb77ee1f087dcc3883dceb15a0203d49909e6cbc1d678192857d910b186)
FetchContent_Declare(android_bcdec
  URL https://codeload.github.com/iOrange/bcdec/tar.gz/80859ed3b7afb1c527a2a99d70c61457bea72d0c
  DOWNLOAD_DIR "${NXRT_DEPS_DIR}"
  URL_HASH SHA256=c54b589fd1db768994c8bb4bbe9dbd658fb9401ce56cb7a1c544cb1ca2c0a033
  SOURCE_SUBDIR none)
set(ASTCENC_CLI OFF CACHE BOOL "" FORCE)
set(ASTCENC_DECOMPRESSOR ON CACHE BOOL "" FORCE)
set(ASTCENC_SHAREDLIB OFF CACHE BOOL "" FORCE)
set(ASTCENC_ISA_NONE ON CACHE BOOL "" FORCE)
foreach(isa NATIVE AVX2 SSE41 SSE2 NEON SVE_128 SVE_256)
  set(ASTCENC_ISA_${isa} OFF CACHE BOOL "" FORCE)
endforeach()
set(ASTCENC_WERROR OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(android_astcenc android_bcdec)
add_library(nxrt_android_texture_codec STATIC codec_portable.cpp)
target_include_directories(nxrt_android_texture_codec PRIVATE
  "${android_astcenc_SOURCE_DIR}/Source" "${android_bcdec_SOURCE_DIR}"
  "${runtime}/src/gfx/nvn")
target_include_directories(nxrt_android_texture_codec PUBLIC
  "${CMAKE_CURRENT_LIST_DIR}/../../tools/textures/include")
target_compile_definitions(nxrt_android_texture_codec PUBLIC NXRT_PORTABLE_TEXTURE_CODEC=1)
# bcdec aliases byte blocks and uses plain char to sign-extend BC4/BC5 endpoints.
# Android ARM64 defaults to unsigned char; keep this contract local to the provider.
target_compile_options(nxrt_android_texture_codec PRIVATE -fno-strict-aliasing -fsigned-char)
target_link_libraries(nxrt_android_texture_codec PUBLIC nxrt_volk PRIVATE astcdec-none-static)
