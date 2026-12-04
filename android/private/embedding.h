// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <android/asset_manager.h>
#include <jni.h>
#include <nxrecomp/ctx.h>
#include <span>
#include <string>
#include "window/window_handoff.h"

namespace nxrt::external {
struct ModuleSpec {
    const NxModule* descriptor;
    const uint32_t* abi;
    const uint32_t* lifecycle;
    const char* name;
    uint32_t index;
    uint64_t base;
    uint64_t entry;
    const char* asset;
};
std::span<const ModuleSpec> modules();
// Call only during single-worker bootstrap, before guest entry. Failure is fatal to that bootstrap.
bool load_modules(AAssetManager* assets, std::string& error);
bool link_and_register_modules(std::string& error);
}

// Required from the explicitly supplied embedding. Public JNI_OnLoad validates generated descriptors first.
extern "C" jint nxrt_external_jni_on_load(JavaVM* vm, void* reserved);
