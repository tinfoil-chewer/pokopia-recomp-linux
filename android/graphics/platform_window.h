// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>

struct ANativeWindow;

namespace nxrt::android_gfx {

// Render/control worker only, not the UI thread. The window is retained until detached.
// Suspend/release every Vulkan surface (or destroy its Renderer/Device) before replacing/detaching it.
bool attach_window(ANativeWindow* window, std::string* error = nullptr);
bool detach_window(std::string* error = nullptr);

#ifndef __ANDROID__
// Software-only host WSI tests use VK_EXT_headless_surface, never a desktop window.
bool attach_test_surface(uint32_t width, uint32_t height, std::string* error = nullptr);
#endif

}  // namespace nxrt::android_gfx
