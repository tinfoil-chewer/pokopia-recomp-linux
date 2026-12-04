# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.25)
project(nxrt_posix_core_tests LANGUAGES CXX)
add_subdirectory(.. runtime-core)
set(tests "${CMAKE_CURRENT_LIST_DIR}/../../../runtime/tests")
add_executable(nxrt_posix_core_tests
  "${tests}/test_main.cpp"
  "${tests}/test_hooks.cpp"
  "${tests}/test_eh.cpp"
  "${tests}/test_eh_abi3.cpp"
  "${tests}/test_eh_typeinfo.cpp")
target_sources(nxrt_posix_core_tests PRIVATE "${tests}/test_svc_thread_query.cpp" "${tests}/test_ipc.cpp"
  "${tests}/test_svc_fs_romfs.cpp" "${tests}/test_svc_sync.cpp" test_bootstrap_info.cpp test_lifecycle.cpp test_process_exit.cpp test_sleep.cpp)
target_link_libraries(nxrt_posix_core_tests PRIVATE nxrt_android_core)
target_include_directories(nxrt_posix_core_tests PRIVATE "${tests}")
target_compile_definitions(nxrt_posix_core_tests PRIVATE NXRT_TEST_ASSET_FREE)
target_compile_options(nxrt_posix_core_tests PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers)
enable_testing()
foreach(group hooks eh eh_abi3 eh_typeinfo svc_thread_query ipc svc_fs_romfs svc_sync bootstrap_info lifecycle process_exit svc_sleep)
  add_test(NAME "${group}" COMMAND nxrt_posix_core_tests "${group}")
  set_tests_properties("${group}" PROPERTIES TIMEOUT 30)
endforeach()

add_executable(nxrt_posix_service_tests "${tests}/test_main.cpp" test_services.cpp test_applets.cpp)
target_link_libraries(nxrt_posix_service_tests PRIVATE nxrt_android_core)
target_include_directories(nxrt_posix_service_tests PRIVATE "${tests}")
target_compile_definitions(nxrt_posix_service_tests PRIVATE NXRT_TEST_ASSET_FREE
  NXRT_TEST_FONT_DIR="${CMAKE_CURRENT_LIST_DIR}/../../../runtime/assets/fonts")
target_compile_options(nxrt_posix_service_tests PRIVATE -Wall -Wextra -Werror -Wno-missing-field-initializers)
add_test(NAME services COMMAND nxrt_posix_service_tests services)
add_test(NAME applets COMMAND nxrt_posix_service_tests applets)
set_tests_properties(services applets PROPERTIES TIMEOUT 30)
