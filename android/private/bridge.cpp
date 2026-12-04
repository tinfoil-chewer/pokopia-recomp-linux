// SPDX-License-Identifier: GPL-3.0-or-later
#include "embedding.h"
#include <nxrt/dispatch.h>
#include <nxrt/module.h>
#include <nxrt/nxmodule.h>
#include <android/log.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

namespace nxrt::external {
namespace {
bool validate(std::string& error) {
    for (const auto& spec : modules()) {
        const auto* module = spec.descriptor;
        if (*spec.abi != NXRECOMP_ABI_VERSION || *spec.lifecycle != NXRECOMP_LIFECYCLE_VERSION ||
            !module->name || std::strcmp(module->name, spec.name) || module->index != spec.index ||
            module->base != spec.base || !module->fns || module->nfns <= 0 ||
            spec.entry >= module->text_end) {
            error = std::string(spec.name) + ": generated ABI/lifecycle/layout differs from manifest";
            return false;
        }
        const auto* end = module->fns + module->nfns;
        const auto* entry = std::lower_bound(module->fns, end, spec.entry,
            [](const FnEntry& function, uint64_t address) { return function.addr < address; });
        if (entry == end || entry->addr != spec.entry || !entry->fn) {
            error = std::string(spec.name) + ": manifest entry was not lifted";
            return false;
        }
    }
    return true;
}
}

bool load_modules(AAssetManager* assets, std::string& error) {
    error.clear();
    if (!assets || !nxrt::modules().empty() || !validate(error)) {
        if (error.empty()) error = "asset manager missing or process already has loaded modules";
        return false;
    }
    const auto fail = [&](const std::string& message) {
        error = message;
        modules_unload_all();
        return false;
    };
    for (const auto& spec : modules()) {
        std::unique_ptr<AAsset, decltype(&AAsset_close)> asset(
            AAssetManager_open(assets, spec.asset, AASSET_MODE_STREAMING), AAsset_close);
        if (!asset) return fail(std::string(spec.name) + ": bundled NSO is missing");
        const auto length = AAsset_getLength64(asset.get());
        if (length <= 0) return fail(std::string(spec.name) + ": empty bundled NSO");
        std::vector<uint8_t> bytes;
        try {
            bytes.resize(static_cast<size_t>(length));
        } catch (const std::bad_alloc&) {
            return fail(std::string(spec.name) + ": NSO input allocation failed");
        }
        size_t offset = 0;
        while (offset < bytes.size()) {
            const int count = AAsset_read(asset.get(), bytes.data() + offset,
                                          std::min<size_t>(bytes.size() - offset, 1024 * 1024));
            if (count <= 0) return fail(std::string(spec.name) + ": incomplete NSO asset read");
            offset += static_cast<size_t>(count);
        }
        std::string detail;
        if (!module_load_nso_memory(bytes.data(), bytes.size(), {spec.name, spec.base}, &detail))
            return fail(std::string(spec.name) + ": NSO loader failed: " + detail);
    }
    return true;
}

bool link_and_register_modules(std::string& error) {
    error.clear();
    const auto loaded = nxrt::modules();
    if (loaded.size() != modules().size() || !nxmodules().empty() || !validate(error)) {
        if (error.empty()) error = "link requires exactly the four fresh, unregistered NSO images";
        return false;
    }
    for (const auto& spec : modules()) {
        const auto image = std::find_if(loaded.begin(), loaded.end(), [&](const Module* candidate) {
            return candidate->base() == spec.base && candidate->name() == spec.name;
        });
        if (image == loaded.end()) {
            error = std::string(spec.name) + ": loaded NSO does not match generated descriptor";
            return false;
        }
    }
    if (!module_link_all()) {
        error = "NSO linking failed; missing host-SDK adaptation is not substituted";
        return false;
    }
    for (const auto& spec : modules()) {
        const auto image = std::find_if(loaded.begin(), loaded.end(),
            [&](const Module* candidate) { return candidate->base() == spec.base; });
        const auto result = nxmodule_register(*image, spec.descriptor, *spec.abi, *spec.lifecycle);
        if (!result.ok()) {
            error = std::string(spec.name) + ": generated registration failed: " + result.message;
            return false;
        }
    }
    if (!nxmodules_require_lifecycle()) {
        error = "generated lifecycle enforcement failed";
        return false;
    }
    return true;
}
}

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void* reserved) {
    std::string error;
    if (!nxrt::external::validate(error)) {
        __android_log_print(ANDROID_LOG_ERROR, "PokopiaExternal", "%s", error.c_str());
        return JNI_ERR;
    }
    const auto version = nxrt_external_jni_on_load(vm, reserved);
    if (version != JNI_VERSION_1_6) {
        __android_log_print(ANDROID_LOG_ERROR, "PokopiaExternal", "Embedding rejected JNI initialization");
        return JNI_ERR;
    }
    return version;
}
