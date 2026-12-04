// SPDX-License-Identifier: GPL-3.0-or-later
// GPU boundary without a GPU: for unit tests of the api files (scripts\nvn_unit.ps1 links this file instead of the real back end).
// The real implementation is nvn_gpu.cpp; the build excludes this file from the library (see cmake/gfx.cmake).
#include <atomic>
#include <chrono>

#include "nvn_gpu.h"
#include "nvn_device_caps.h"
#include "nxrt/log.h"

namespace nxrt::nvn::be {
// Destructors of host objects that own GPU resources (defined here so tests link without Vulkan).
Texture::~Texture() {}
MemoryPool::~MemoryPool() {}
}  // namespace nxrt::nvn::be

namespace nxrt::nvn::be::gpu {
namespace {
std::atomic<uint64_t> g_serial{0};
}
bool active() { return false; }
bool debug_labels() { return false; }
NVNqueueGetErrorResult queue_error() { return NVN_QUEUE_GET_ERROR_RESULT_GPU_NO_ERROR; }
void note_unsupported(const char* what) { NXLOG_W("nvn.gpu", "not implemented, skipped: %s (no NVN backend)", what); }
int device_info(int info, int virtual_value) { return device_info_with_caps(info, virtual_value, DeviceInfoCaps{}); }
uint64_t submit(const std::vector<Ref<CmdList>>& lists) { (void)lists; return ++g_serial; }
uint64_t flush() { return g_serial.load(); }
void finish() {}
uint64_t last_serial() { return g_serial.load(); }
bool wait_serial(uint64_t, uint64_t) { return true; }
bool serial_done(uint64_t) { return true; }
void present(Window*, int) {}
void destroy_texture_gpu(TexGpu*) {}
void destroy_pool_gpu(PoolGpu*) {}
void release_texture_gpu(Texture*) {}
void prefetch_pool(MemoryPool*) {}
void prewarm_program_shaders(const ShaderInfo* const*) {}
bool diagnostic_device_shader_refused(const ShaderInfo*, std::string& error) { error.clear(); return false; }
uint64_t diagnostic_device_shader_refusal_count() { return 0; }
void program_bound(const ShaderInfo* const*) {}
void mark_texture_cpu_dirty(Texture*) {}
void texture_bound(Texture*) {}
void texture_registered(Texture*) {}
bool download_texture(Texture*) { return false; }
void cpu_will_read(uint64_t, uint64_t) {}
void set_window_modes(int, int) {}
uint64_t timestamp_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
}  // namespace nxrt::nvn::be::gpu
