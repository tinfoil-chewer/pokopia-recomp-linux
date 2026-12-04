// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform_window.h"

#include <volk.h>
#ifdef __ANDROID__
#include <android/native_window.h>
#endif

#include <bit>
#include <mutex>

#include "nxrt/log.h"
#include "nxrt/platform.h"

namespace {
std::mutex window_mutex;
#ifdef __ANDROID__
ANativeWindow* window = nullptr;
#endif
uint32_t live_surfaces = 0;
#ifndef __ANDROID__
uint32_t test_width = 0, test_height = 0;
#endif

bool fail(std::string* error, const char* message) {
    NXLOG_E("android.gfx", "%s", message);
    if (error) *error = message;
    return false;
}
}  // namespace

namespace nxrt::android_gfx {

bool attach_window(ANativeWindow* next, std::string* error) {
    std::lock_guard lock(window_mutex);
    if (live_surfaces) return fail(error, "suspend/release the Vulkan surface before replacing its native window");
    if (!next) return fail(error, "cannot attach a null native window; use detach_window");
#ifdef __ANDROID__
    if (ANativeWindow_getWidth(next) <= 0 || ANativeWindow_getHeight(next) <= 0)
        return fail(error, "native window has no drawable extent");
    ANativeWindow_acquire(next);
    if (window) ANativeWindow_release(window);
    window = next;
    return true;
#else
    return fail(error, "ANativeWindow requires an Android build");
#endif
}

bool detach_window(std::string* error) {
    std::lock_guard lock(window_mutex);
    if (live_surfaces) return fail(error, "suspend/release the Vulkan surface before detaching its native window");
#ifdef __ANDROID__
    if (window) ANativeWindow_release(window);
    window = nullptr;
#else
    test_width = test_height = 0;
#endif
    return true;
}

#ifndef __ANDROID__
bool attach_test_surface(uint32_t width, uint32_t height, std::string* error) {
    std::lock_guard lock(window_mutex);
    if (live_surfaces) return fail(error, "a test surface is still in use");
    if (!width || !height) return fail(error, "test surface extent must be nonzero");
    test_width = width;
    test_height = height;
    return true;
}
#endif

}  // namespace nxrt::android_gfx

namespace nxrt::platform {

bool has_window() {
    std::lock_guard lock(window_mutex);
#ifdef __ANDROID__
    return window != nullptr;
#else
    return test_width != 0 && test_height != 0;
#endif
}

void pixel_size(int* width, int* height) {
    std::lock_guard lock(window_mutex);
#ifdef __ANDROID__
    const int w = window ? ANativeWindow_getWidth(window) : 0;
    const int h = window ? ANativeWindow_getHeight(window) : 0;
#else
    const int w = static_cast<int>(test_width), h = static_cast<int>(test_height);
#endif
    if (width) *width = w;
    if (height) *height = h;
}

const char* const* vulkan_instance_extensions(uint32_t* count) {
#ifdef __ANDROID__
    static const char* const extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
#else
    static const char* const extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME};
#endif
    if (count) *count = 2;
    return extensions;
}

bool create_vulkan_surface(void* instance, uint64_t* out) {
    std::lock_guard lock(window_mutex);
    if (!out || !instance) return fail(nullptr, "invalid Vulkan surface output/instance");
    *out = 0;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
#ifdef __ANDROID__
    if (!window || !vkCreateAndroidSurfaceKHR) return fail(nullptr, "Android native window/surface extension unavailable");
    VkAndroidSurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};
    info.window = window;
    const VkResult result = vkCreateAndroidSurfaceKHR(static_cast<VkInstance>(instance), &info, nullptr, &surface);
#else
    if (!test_width || !test_height || !vkCreateHeadlessSurfaceEXT)
        return fail(nullptr, "software test surface or VK_EXT_headless_surface unavailable");
    VkHeadlessSurfaceCreateInfoEXT info{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
    const VkResult result = vkCreateHeadlessSurfaceEXT(static_cast<VkInstance>(instance), &info, nullptr, &surface);
#endif
    if (result != VK_SUCCESS) {
        NXLOG_E("android.gfx", "Vulkan surface creation failed: %d", result);
        return false;
    }
    ++live_surfaces;
    *out = std::bit_cast<uint64_t>(surface);
    return true;
}

void destroy_vulkan_surface(void* instance, uint64_t handle) {
    if (!instance || !handle) return;
    std::lock_guard lock(window_mutex);
    vkDestroySurfaceKHR(static_cast<VkInstance>(instance), std::bit_cast<VkSurfaceKHR>(handle), nullptr);
    if (live_surfaces) --live_surfaces;
}

}  // namespace nxrt::platform
