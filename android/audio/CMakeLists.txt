# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.25)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(nxrt_audio_component LANGUAGES CXX)
  enable_testing()
  add_subdirectory(../core "${CMAKE_CURRENT_BINARY_DIR}/core" EXCLUDE_FROM_ALL)
endif()
find_package(Threads REQUIRED)
set(audio_runtime "${CMAKE_CURRENT_LIST_DIR}/../../runtime")
add_library(nxrt_android_audio STATIC
  "${audio_runtime}/src/services/audio.cpp"
  "${audio_runtime}/src/services/audio_out.cpp"
  "${audio_runtime}/src/services/audio_sink.cpp"
  "${audio_runtime}/src/services/audio_paced.cpp"
  "${audio_runtime}/src/services/audio_wav.cpp"
  "${audio_runtime}/src/services/audren/Integration/HostAudioDevice.cpp")
target_include_directories(nxrt_android_audio PUBLIC "${audio_runtime}/include" "${audio_runtime}/../recomp/include")
target_compile_features(nxrt_android_audio PUBLIC cxx_std_20)
set_target_properties(nxrt_android_audio PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
target_compile_options(nxrt_android_audio PRIVATE -Wall -Wextra -Werror
  -Wno-unused-parameter -Wno-missing-field-initializers)
target_link_libraries(nxrt_android_audio PUBLIC Threads::Threads)
if(ANDROID)
  target_sources(nxrt_android_audio PRIVATE aaudio_sink.cpp)
  target_link_libraries(nxrt_android_audio PUBLIC aaudio)
endif()

option(NXRT_AUDIO_PROBE "Build the real Android AAudio lifecycle probe" OFF)
if(NXRT_AUDIO_PROBE)
  if(NOT ANDROID)
    message(FATAL_ERROR "NXRT_AUDIO_PROBE requires an Android NDK toolchain")
  endif()
  add_executable(nxrt_aaudio_probe aaudio_probe.cpp)
  target_compile_features(nxrt_aaudio_probe PRIVATE cxx_std_20)
  target_compile_options(nxrt_aaudio_probe PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(nxrt_aaudio_probe PRIVATE
    "$<LINK_GROUP:RESCAN,nxrt_android_audio,nxrt_android_core>")
endif()

option(NXRT_AUDIO_TESTS "Build asset-free audio component tests" ON)
if(NXRT_AUDIO_TESTS)
  add_executable(nxrt_audio_tests
    "${audio_runtime}/tests/test_main.cpp"
    "${audio_runtime}/tests/test_audio_paced.cpp"
    "${audio_runtime}/tests/test_svc_audren_types.cpp"
    "${audio_runtime}/tests/test_svc_audren_cmdlist.cpp"
    "${audio_runtime}/tests/test_svc_audren_dec.cpp"
    "${audio_runtime}/tests/test_svc_audren_mix.cpp"
    "${audio_runtime}/tests/test_svc_audren_effect.cpp"
    "${audio_runtime}/tests/test_svc_audren_upd.cpp"
    "${audio_runtime}/tests/test_svc_audren_sys.cpp"
    audio_offline_test.cpp)
  target_compile_definitions(nxrt_audio_tests PRIVATE NXRT_TEST_ASSET_FREE)
  target_include_directories(nxrt_audio_tests PRIVATE "${audio_runtime}/tests")
  target_compile_features(nxrt_audio_tests PRIVATE cxx_std_20)
  # The registry in core references services in audio; services reference IPC in core.
  target_link_libraries(nxrt_audio_tests PRIVATE
    "$<LINK_GROUP:RESCAN,nxrt_android_audio,nxrt_android_core>")
  if(NOT CMAKE_CROSSCOMPILING)
    add_test(NAME android_audio_offline COMMAND nxrt_audio_tests)
    set_tests_properties(android_audio_offline PROPERTIES TIMEOUT 30)
    add_executable(nxrt_aaudio_boundary_tests aaudio_sink.cpp tests/aaudio_test.cpp
      "${audio_runtime}/src/services/audio_sink.cpp" "${audio_runtime}/tests/test_main.cpp")
    target_compile_definitions(nxrt_aaudio_boundary_tests PRIVATE NXRT_AAUDIO_TEST_BACKEND NXRT_TEST_ASSET_FREE)
    target_include_directories(nxrt_aaudio_boundary_tests PRIVATE "${audio_runtime}/tests")
    target_compile_features(nxrt_aaudio_boundary_tests PRIVATE cxx_std_20)
    target_compile_options(nxrt_aaudio_boundary_tests PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(nxrt_aaudio_boundary_tests PRIVATE "$<LINK_GROUP:RESCAN,nxrt_android_audio,nxrt_android_core>")
    add_test(NAME android_aaudio_boundary COMMAND nxrt_aaudio_boundary_tests)
    set_tests_properties(android_aaudio_boundary PROPERTIES TIMEOUT 30)
  endif()
endif()
