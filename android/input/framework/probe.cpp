// SPDX-License-Identifier: GPL-3.0-or-later
#include "android_input.h"
#include "hid_shm.h"
#include "services_internal.h"
#include "nxrt/config.h"
#include "nxrt/hipc.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include <array>
#include <cstring>
#include <jni.h>
#include <stdexcept>

namespace {
uint32_t server, resource, memory_handle;
std::shared_ptr<nxrt::kernel::KSharedMemory> memory;
template<class T> T read(const uint8_t* bytes, size_t offset) {
    T value;
    std::memcpy(&value, bytes + offset, sizeof value);
    return value;
}
nxrt::hipc::Message call(uint32_t handle, uint32_t command, uint32_t argument = 1) {
    nxrt::hipc::Message request, reply;
    request.type = 4;
    request.raw.resize(32);
    const uint32_t header[] = {0x49434653, 0, command, 0, argument, 0, 0, 0};
    std::memcpy(request.raw.data(), header, sizeof header);
    alignas(16) std::array<uint32_t, 64> words{};
    std::string error;
    if (!nxrt::hipc::build(request, words.data(), words.size(), &error)
        || nxrt::ipc::send_sync_request(nullptr, handle,
            reinterpret_cast<uintptr_t>(words.data()), sizeof words)
        || !nxrt::hipc::parse(words.data(), words.size(), reply, &error)
        || reply.raw.size() < 16 || read<uint32_t>(reply.raw.data(), 0) != 0x4f434653
        || read<uint32_t>(reply.raw.data(), 8))
        throw std::runtime_error("production HID IPC failed");
    return reply;
}
void stop() {
    nxrt::services::hid_reset();
    for (uint32_t handle : {memory_handle, resource, server})
        if (handle) nxrt::kernel::handle_close(handle);
    memory_handle = resource = server = 0;
    memory.reset();
    nxrt::ipc::registry_reset();
    nxrt::kernel::kernel_reset();
    nxrt::mem::shutdown();
}
}

extern "C" JNIEXPORT void JNICALL
Java_org_pokopia_inputproof_ProbeActivity_nativeStart(JNIEnv* env, jclass) {
    try {
        nxrt::LogOptions options;
        options.path = "";
        nxrt::log_init(options);
        nxrt::config_set("am", "operation_mode", "docked");
        if (!nxrt::mem::init()) throw std::runtime_error("production memory initialization failed");
        nxrt::services::register_hid();
        nxrt::services::hid_set_background_sampling(false);
        if (nxrt::ipc::connect_named_port("hid", &server)) throw std::runtime_error("HID port missing");
        const auto created = call(server, 0);
        if (created.move.size() != 1) throw std::runtime_error("HID resource handle missing");
        resource = created.move[0];
        const auto shared = call(resource, 0);
        if (shared.copy.size() != 1) throw std::runtime_error("HID shared-memory handle missing");
        memory_handle = shared.copy[0];
        memory = nxrt::kernel::handle_as<nxrt::kernel::KSharedMemory>(memory_handle);
        if (!memory || memory->size != 0x40000) throw std::runtime_error("invalid HID shared memory");
        call(server, 100);
        call(server, 103);
    } catch (const std::exception& error) {
        stop();
        env->ThrowNew(env->FindClass("java/lang/IllegalStateException"), error.what());
    }
}

extern "C" JNIEXPORT jlongArray JNICALL
Java_org_pokopia_inputproof_ProbeActivity_nativeSnapshot(JNIEnv* env, jclass) {
    if (!memory) {
        env->ThrowNew(env->FindClass("java/lang/IllegalStateException"), "HID proof not initialized");
        return nullptr;
    }
    nxrt::services::hid_sample_once();
    const auto* entry = reinterpret_cast<const uint8_t*>(memory->host) + 0x9a00;
    const uint64_t index = read<uint64_t>(entry, 0x28 + 0x10);
    if (index >= 17) {
        env->ThrowNew(env->FindClass("java/lang/IllegalStateException"), "invalid HID ring index");
        return nullptr;
    }
    const auto* sample = entry + 0x28 + 0x20 + index * 0x30;
    jlong connected = 0;
    for (unsigned slot = 0; slot < 8; ++slot)
        if (read<uint32_t>(entry + slot * 0x5000, 0)) connected |= 1ll << slot;
    const jlong values[] = {read<uint32_t>(entry, 0), static_cast<jlong>(read<uint64_t>(sample, 0x10)),
        read<int32_t>(sample, 0x18), read<int32_t>(sample, 0x1c),
        read<int32_t>(sample, 0x20), read<int32_t>(sample, 0x24), read<uint32_t>(sample, 0x28), connected};
    auto result = env->NewLongArray(8);
    if (result) env->SetLongArrayRegion(result, 0, 8, values);
    return result;
}

extern "C" JNIEXPORT void JNICALL
Java_org_pokopia_inputproof_ProbeActivity_nativeStop(JNIEnv*, jclass) { stop(); }
