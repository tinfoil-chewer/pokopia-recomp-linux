// SPDX-License-Identifier: GPL-3.0-or-later
#include "lifted_ipc.h"
#include "lifecycle_fixture.h"
#include "process_exit_jni.h"
#include "nxrt/process_exit.h"
#include "nxrt/log.h"
#include <android/log.h>
#include <jni.h>

namespace {
void android_log(nxrt::LogLevel level, const char* text, void*) {
    __android_log_write(level == nxrt::LogLevel::Error ? ANDROID_LOG_ERROR :
                        level == nxrt::LogLevel::Warn ? ANDROID_LOG_WARN : ANDROID_LOG_INFO,
                        "PokopiaSynthetic", text);
}
}
extern "C" JNIEXPORT jboolean JNICALL
Java_org_pokopia_synthetic_MainActivity_installExitController(JNIEnv* env, jclass cls) {
    return nxrt::android::install_process_exit(env, cls);
}
extern "C" JNIEXPORT jint JNICALL
Java_org_pokopia_synthetic_MainActivity_requestExit(JNIEnv*, jclass) {
    return nxrt::process_exit::request_host_exit();
}
extern "C" JNIEXPORT jstring JNICALL
Java_org_pokopia_synthetic_MainActivity_runProof(JNIEnv* env, jclass, jstring directory) {
    nxrt::log_set_sink(android_log, nullptr);
    std::string report;
    const char* path = directory ? env->GetStringUTFChars(directory, nullptr) : nullptr;
    if (!path) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        report = "FAIL: app-private error-context directory unavailable";
    } else {
        const std::string private_directory(path);
        env->ReleaseStringUTFChars(directory, path);
        if (private_directory.empty())
            report = "FAIL: app-private error-context directory is empty";
        else
            run_lifted_ipc(report, true, false, private_directory);
    }
    fixture_publish(report);
    nxrt::log_set_sink(nullptr, nullptr);
    return env->NewStringUTF(report.c_str());
}
extern "C" JNIEXPORT void JNICALL
Java_org_pokopia_synthetic_MainActivity_submitHostState(JNIEnv*, jclass, jboolean resumed,
                                                       jboolean focused, jboolean surface) {
    fixture_host_state(resumed, focused, surface);
}
extern "C" JNIEXPORT jstring JNICALL
Java_org_pokopia_synthetic_MainActivity_pollStatus(JNIEnv* env, jclass) {
    return env->NewStringUTF(fixture_status().c_str());
}
