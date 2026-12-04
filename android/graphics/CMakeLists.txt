# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.25)
project(pokopia_android_graphics LANGUAGES C CXX)
option(NXRT_ANDROID_GUEST_PROBE "Link the complete production NVN backend into the asset-free app" OFF)

if(WIN32)
  message(FATAL_ERROR "Use the normal runtime graphics build on Windows")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(runtime "${CMAKE_CURRENT_LIST_DIR}/../../runtime")
set(NXRT_DEPS_DIR "${CMAKE_BINARY_DIR}/downloads" CACHE PATH "Isolated pinned graphics archives")
set(NXRT_GFX_WITH_SDL OFF CACHE BOOL "" FORCE)
set(NXRT_GFX_WITH_IMGUI OFF CACHE BOOL "" FORCE)
include("${runtime}/cmake/gfx_deps.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/texture_codec_deps.cmake")
if(NOT TARGET nxrt_android_core)
  add_subdirectory(../core core)
endif()

# Production device, swapchain, NVN presentation and masked-clear implementations.
# This is not yet the complete NVN guest entrypoint/command replay target.
add_library(nxrt_android_graphics STATIC
  platform_window.cpp
  frame_events.cpp
  gpu_error_events.cpp
  slice.cpp
  "${runtime}/src/diag/ftrace.cpp"
  "${runtime}/src/diag/gauge.cpp"
  "${runtime}/src/services/display_vsync.cpp"
  "${runtime}/src/gfx/vk_device.cpp"
  "${runtime}/src/gfx/fragment_ordering.cpp"
  "${runtime}/src/gfx/vk_renderer.cpp"
  "${runtime}/src/gfx/vma_impl.cpp"
  "${runtime}/src/gfx/frame_limiter.cpp"
  "${runtime}/src/gfx/extras/extras_state.cpp"
  "${runtime}/src/gfx/extras/hdr_math.cpp"
  "${runtime}/src/gfx/extras/lowlat.cpp"
  "${runtime}/src/gfx/nvn/nvn_present_pass.cpp"
  "${runtime}/src/gfx/nvn/nvn_mask_clear.cpp")
target_include_directories(nxrt_android_graphics PUBLIC "${runtime}/include" "${CMAKE_CURRENT_LIST_DIR}"
  PRIVATE "${runtime}/src/gfx" "${runtime}/src/gfx/nvn")
target_compile_definitions(nxrt_android_graphics PRIVATE NXRT_GFX_NO_PNG
  VMA_STATIC_VULKAN_FUNCTIONS=0 VMA_DYNAMIC_VULKAN_FUNCTIONS=1)
target_link_libraries(nxrt_android_graphics PUBLIC nxrt_android_core nxrt_volk nxrt_vma)
target_compile_options(nxrt_android_graphics PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
if(NOT TARGET nxrt_window_mailbox)
  add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../private/window" "${CMAKE_CURRENT_BINARY_DIR}/window-handoff")
endif()

file(GLOB nvn_sources CONFIGURE_DEPENDS "${runtime}/src/gfx/nvn/*.cpp")
list(FILTER nvn_sources EXCLUDE REGEX "nvn_(gpu_stub|mask_clear|present_pass)[.]cpp$")
add_library(nxrt_android_nvn STATIC EXCLUDE_FROM_ALL ${nvn_sources}
  host_vi.cpp
  write_watch_unavailable.cpp
  "${CMAKE_CURRENT_LIST_DIR}/../../tools/tiling/src/tegra_tiling.cpp"
  "${runtime}/src/gfx/gfx_tuning.cpp"
  "${runtime}/src/gfx/extras/output_pass.cpp"
  "${runtime}/src/gfx/extras/temporal.cpp"
  "${runtime}/src/gfx/extras/hdr_nvn.cpp"
  "${runtime}/src/gfx/extras/hdr_tonemap_patch.cpp"
  "${runtime}/src/gfx/extras/fsr1_consts.cpp"
  "${runtime}/src/gfx/extras/fsr1_spatial.cpp"
  "${runtime}/src/gfx/extras/nis_spatial.cpp")
target_include_directories(nxrt_android_nvn PUBLIC "${runtime}/src/gfx/nvn/third_party"
  PRIVATE "${runtime}/src/gfx" "${runtime}/src/gfx/nvn"
  "${CMAKE_CURRENT_LIST_DIR}/../../tools/tiling/include"
  "${CMAKE_CURRENT_LIST_DIR}/../../tools/textures/include")
target_link_libraries(nxrt_android_nvn PUBLIC nxrt_android_graphics nxrt_zstd nxrt_android_texture_codec)
target_compile_options(nxrt_android_nvn PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
if(NOT ANDROID)
  enable_testing()
endif()
add_subdirectory(../telemetry telemetry)
if(ANDROID)
  target_link_libraries(nxrt_android_graphics PUBLIC android log)
  add_library(pokopia_graphics SHARED jni.cpp)
  if(NXRT_ANDROID_GUEST_PROBE)
    target_sources(pokopia_graphics PRIVATE guest_scene.cpp)
    target_include_directories(pokopia_graphics PRIVATE
      "${runtime}/tests" "${runtime}/tests/gfx" "${runtime}/src/gfx/nvn")
    target_compile_definitions(pokopia_graphics PRIVATE NXRT_ANDROID_GUEST_PROBE=1)
    target_link_libraries(pokopia_graphics PRIVATE nxrt_android_nvn)
  else()
    target_link_libraries(pokopia_graphics PRIVATE nxrt_android_graphics)
  endif()
  target_link_libraries(pokopia_graphics PRIVATE nxrt_android_window_handoff nxrt_android_telemetry)
  target_link_options(pokopia_graphics PRIVATE "-Wl,--no-undefined" "-Wl,-z,max-page-size=16384")
else()
  foreach(shader ordering.vert ordering_color.frag ordering_storage.frag ordering_unordered.frag
      ordering_nvn.vert ordering_nvn_color.frag ordering_nvn_bits.frag)
    string(REPLACE "." "_" symbol "${shader}")
    set(ordering_source "${shader}")
    set(ordering_defines "")
    if(shader STREQUAL "ordering_unordered.frag")
      set(ordering_source ordering_storage.frag)
      set(ordering_defines -DNO_INTERLOCK=1)
    elseif(shader STREQUAL "ordering_nvn_color.frag" OR shader STREQUAL "ordering_nvn_bits.frag")
      set(ordering_source ordering_color.frag)
      set(ordering_defines -DNVN_ORDERING=1)
      if(shader STREQUAL "ordering_nvn_bits.frag")
        list(APPEND ordering_defines -DNVN_ORDERING_BITWISE=1)
      endif()
    endif()
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${shader}.h"
      COMMAND glslangValidator -V --target-env vulkan1.1 --vn "${symbol}"
        ${ordering_defines}
        "-I${CMAKE_CURRENT_LIST_DIR}/fixtures"
        -o "${CMAKE_CURRENT_BINARY_DIR}/${shader}.h" "${CMAKE_CURRENT_LIST_DIR}/fixtures/${ordering_source}"
      DEPENDS "fixtures/${ordering_source}" fixtures/ordering_operation.glsl VERBATIM)
    list(APPEND ordering_headers "${CMAKE_CURRENT_BINARY_DIR}/${shader}.h")
  endforeach()
  add_executable(pokopia_fragment_ordering_probe EXCLUDE_FROM_ALL ordering_probe.cpp ${ordering_headers})
  target_include_directories(pokopia_fragment_ordering_probe PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(pokopia_fragment_ordering_probe PRIVATE nxrt_android_graphics)
  add_executable(pokopia_ordered_nvn_probe EXCLUDE_FROM_ALL ordering_nvn_probe.cpp ${ordering_headers})
  target_include_directories(pokopia_ordered_nvn_probe PRIVATE "${CMAKE_CURRENT_BINARY_DIR}"
    "${runtime}/tests" "${runtime}/tests/gfx" "${runtime}/src/gfx/nvn")
  target_link_libraries(pokopia_ordered_nvn_probe PRIVATE nxrt_android_nvn)
  add_executable(pokopia_graphics_probe probe.cpp)
  target_link_libraries(pokopia_graphics_probe PRIVATE nxrt_android_graphics)
  add_executable(pokopia_texture_codec_tests texture_codec_tests.cpp)
  target_include_directories(pokopia_texture_codec_tests PRIVATE "${runtime}/src/gfx/nvn")
  target_link_libraries(pokopia_texture_codec_tests PRIVATE nxrt_android_texture_codec)
  add_test(NAME android_texture_codec COMMAND pokopia_texture_codec_tests)
  add_executable(pokopia_texture_fallback_probe EXCLUDE_FROM_ALL texture_fallback_probe.cpp)
  target_include_directories(pokopia_texture_fallback_probe PRIVATE
    "${runtime}/tests" "${runtime}/tests/gfx" "${runtime}/src/gfx/nvn"
    "${CMAKE_CURRENT_LIST_DIR}/../../tools/tiling/include")
  target_link_libraries(pokopia_texture_fallback_probe PRIVATE nxrt_android_nvn nxrt_android_telemetry)
  add_test(NAME android_production_nvn_graphics COMMAND pokopia_graphics_probe)
  set_tests_properties(android_production_nvn_graphics PROPERTIES TIMEOUT 30)
  foreach(shader vertex32.vert magenta.frag)
    string(REPLACE "." "_" symbol "${shader}")
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${shader}.h"
      COMMAND glslangValidator -V --target-env vulkan1.1 --vn "${symbol}"
        -o "${CMAKE_CURRENT_BINARY_DIR}/${shader}.h" "${CMAKE_CURRENT_LIST_DIR}/fixtures/${shader}"
      DEPENDS "fixtures/${shader}" VERBATIM)
    list(APPEND fixture_headers "${CMAKE_CURRENT_BINARY_DIR}/${shader}.h")
  endforeach()
  add_executable(pokopia_guest_nvn_probe EXCLUDE_FROM_ALL guest_probe.cpp guest_scene.cpp)
  add_executable(pokopia_vertex32_nvn_probe EXCLUDE_FROM_ALL
    guest_probe.cpp guest_scene.cpp vertex_probe.cpp ${fixture_headers})
  target_compile_definitions(pokopia_vertex32_nvn_probe PRIVATE NXRT_VERTEX32_ORACLE)
  foreach(probe pokopia_guest_nvn_probe pokopia_vertex32_nvn_probe)
    target_include_directories(${probe} PRIVATE
      "${CMAKE_CURRENT_BINARY_DIR}"
      "${runtime}/tests" "${runtime}/tests/gfx" "${runtime}/src/gfx/nvn"
      "${CMAKE_CURRENT_LIST_DIR}/../../tools/textures/include")
    target_link_libraries(${probe} PRIVATE nxrt_android_nvn)
  endforeach()
  add_executable(pokopia_nvn_device_caps_tests
    "${runtime}/tests/test_main.cpp" "${runtime}/tests/gfx/test_nvn_device_caps.cpp"
    "${runtime}/src/gfx/nvn/nvn_device_caps.cpp")
  target_include_directories(pokopia_nvn_device_caps_tests PRIVATE "${runtime}/tests" "${runtime}/src/gfx/nvn")
  target_compile_definitions(pokopia_nvn_device_caps_tests PRIVATE NXRT_TEST_ASSET_FREE)
  target_link_libraries(pokopia_nvn_device_caps_tests PRIVATE nxrt_android_graphics)
  add_test(NAME android_nvn_device_capabilities COMMAND pokopia_nvn_device_caps_tests)
  add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/subgroup_refusal.comp.h"
    COMMAND glslangValidator -V --target-env vulkan1.1 --vn subgroup_refusal_comp
      -o "${CMAKE_CURRENT_BINARY_DIR}/subgroup_refusal.comp.h"
      "${CMAKE_CURRENT_LIST_DIR}/fixtures/subgroup_refusal.comp"
    DEPENDS fixtures/subgroup_refusal.comp VERBATIM)
  add_executable(pokopia_nvn_subgroup_tests
    "${runtime}/tests/test_main.cpp" "${runtime}/tests/gfx/test_nvn_subgroup.cpp"
    "${CMAKE_CURRENT_BINARY_DIR}/subgroup_refusal.comp.h")
  target_include_directories(pokopia_nvn_subgroup_tests PRIVATE "${runtime}/tests" "${runtime}/tests/gfx"
    "${runtime}/src/gfx/nvn" "${CMAKE_CURRENT_BINARY_DIR}")
  target_compile_definitions(pokopia_nvn_subgroup_tests PRIVATE NXRT_TEST_ASSET_FREE NXRT_SUBGROUP_DEVICE_TEST)
  target_link_libraries(pokopia_nvn_subgroup_tests PRIVATE nxrt_android_nvn)
  add_test(NAME android_nvn_subgroup_admission COMMAND pokopia_nvn_subgroup_tests)
  add_executable(pokopia_host_vi_tests "${runtime}/tests/test_main.cpp" host_vi_tests.cpp)
  target_include_directories(pokopia_host_vi_tests PRIVATE "${runtime}/tests" "${runtime}/tests/gfx"
    "${runtime}/src/gfx/nvn")
  target_compile_definitions(pokopia_host_vi_tests PRIVATE NXRT_TEST_ASSET_FREE)
  target_link_libraries(pokopia_host_vi_tests PRIVATE nxrt_android_nvn)
  add_test(NAME android_host_vi_adapter COMMAND pokopia_host_vi_tests)
endif()
