# SPDX-License-Identifier: GPL-3.0-or-later
if(WIN32)
  message(FATAL_ERROR "The experimental Android runtime core requires Linux/Android")
endif()
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
set(runtime "${CMAKE_CURRENT_LIST_DIR}/../../runtime")
add_library(nxrt_posix_memory STATIC "${runtime}/src/mem/memory_posix.cpp")
target_include_directories(nxrt_posix_memory PUBLIC "${runtime}/include")
target_compile_features(nxrt_posix_memory PUBLIC cxx_std_20)
set_target_properties(nxrt_posix_memory PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
target_compile_options(nxrt_posix_memory PRIVATE -Wall -Wextra -Werror)

add_library(nxrt_android_core STATIC
  "${runtime}/src/loader/module.cpp"
  "${runtime}/src/loader/nso.cpp"
  "${runtime}/src/core/dispatch.cpp"
  "${runtime}/src/core/nxmodule.cpp"
  "${runtime}/src/core/abi_glue.cpp"
  "${runtime}/src/core/hooks.cpp"
  "${runtime}/src/core/lifecycle.cpp"
  "${runtime}/src/core/process_exit.cpp"
  "${runtime}/src/eh/catch_call.cpp"
  "${runtime}/src/eh/unwind.cpp"
  "${runtime}/src/eh/typeinfo.cpp"
  "${runtime}/src/eh/handlers.cpp"
  "${runtime}/src/diag/config.cpp"
  "${runtime}/src/diag/log.cpp"
  "${runtime}/src/diag/registry.cpp"
  "${runtime}/src/diag/gauge_registry.cpp"
  "${runtime}/src/kernel/thread.cpp"
  "${runtime}/src/kernel/time.cpp"
  "${runtime}/src/kernel/handles.cpp"
  "${runtime}/src/kernel/kernel_sync.cpp"
  "${runtime}/src/kernel/mutex_posix.cpp"
  "${runtime}/src/kernel/svc.cpp"
  "${runtime}/src/kernel/svc_memory.cpp"
  "${runtime}/src/kernel/svc_info.cpp"
  "${runtime}/src/kernel/svc_thread_query.cpp"
  "${runtime}/src/kernel/svc_thread_core.cpp"
  "${runtime}/src/kernel/svc_thread_sleep.cpp"
  "${runtime}/src/kernel/svc_sync.cpp"
  "${runtime}/src/kernel/svc_ipc.cpp"
  "${runtime}/src/ipc/hipc.cpp"
  "${runtime}/src/ipc/ipc.cpp"
  "${runtime}/src/ipc/sm.cpp"
  "${runtime}/src/ipc/stub.cpp")
target_sources(nxrt_android_core PRIVATE
  "${runtime}/src/services/registry.cpp"
  "${runtime}/src/services/logfault.cpp"
  "${runtime}/src/services/common.cpp"
  "${runtime}/src/services/acc.cpp"
  "${runtime}/src/services/am.cpp"
  "${runtime}/src/services/album.cpp"
  "${runtime}/src/services/aoc.cpp"
  "${runtime}/src/services/ectx_posix.cpp"
  "${runtime}/src/services/fs.cpp"
  "${runtime}/src/services/synthetic_save.cpp"
  "${runtime}/src/services/fs_romfs.cpp"
  "${runtime}/src/services/misc.cpp"
  "${runtime}/src/services/network.cpp"
  "${runtime}/src/services/pl.cpp"
  "${runtime}/src/services/power.cpp"
  "${runtime}/src/services/random.cpp"
  "${runtime}/src/services/settings.cpp"
  "${runtime}/src/services/swkbd_prompt.cpp"
  "${runtime}/src/services/time.cpp"
  "${runtime}/src/services/timezone.cpp")
target_link_libraries(nxrt_android_core PUBLIC nxrt_posix_memory Threads::Threads ZLIB::ZLIB)
target_include_directories(nxrt_android_core PUBLIC "${CMAKE_CURRENT_LIST_DIR}/../../recomp/include")
target_compile_features(nxrt_android_core PUBLIC cxx_std_20)
target_compile_options(nxrt_android_core PRIVATE -Wall -Wextra -Werror)
set_target_properties(nxrt_android_core PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
