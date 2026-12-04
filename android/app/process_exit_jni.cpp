// SPDX-License-Identifier: GPL-3.0-or-later
#include "process_exit_jni.h"
#include "nxrt/process_exit.h"
#include <android/log.h>
#include <cstdlib>
#include <mutex>

namespace nxrt::android {
namespace {
struct Binding {
    JavaVM* vm = nullptr;
    jclass activity_class = nullptr;
    jmethodID finish = nullptr;
} binding;
std::mutex install_mutex;
void terminate(process_exit::Reason, void*) { std::_Exit(0); }
void prepare(process_exit::Reason, void* user) {
    auto& target = *static_cast<Binding*>(user);
    JNIEnv* env = nullptr;
    const auto status = target.vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    const bool attach = status == JNI_EDETACHED;
    if ((attach && target.vm->AttachCurrentThread(&env, nullptr) != JNI_OK) ||
        (!attach && status != JNI_OK)) {
        __android_log_write(ANDROID_LOG_ERROR, "PokopiaExit", "Activity finish: JNI attach failed");
        return;
    }
    env->CallStaticVoidMethod(target.activity_class, target.finish);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        __android_log_write(ANDROID_LOG_ERROR, "PokopiaExit", "Activity finish callback failed");
    }
    if (attach) target.vm->DetachCurrentThread();
}
}
bool install_process_exit(JNIEnv* env, jclass activity_class) {
    std::lock_guard guard(install_mutex);
    if (binding.activity_class) return true;
    auto method = env->GetStaticMethodID(activity_class, "finishForNativeExit", "()V");
    if (!method || env->ExceptionCheck()) return false;
    JavaVM* vm = nullptr;
    if (env->GetJavaVM(&vm) != JNI_OK) return false;
    auto retained = static_cast<jclass>(env->NewGlobalRef(activity_class));
    if (!retained) return false;
    binding = {vm, retained, method};
    if (process_exit::install({terminate, prepare, &binding})) return true;
    env->DeleteGlobalRef(retained);
    binding = {};
    return false;
}
} // namespace nxrt::android
