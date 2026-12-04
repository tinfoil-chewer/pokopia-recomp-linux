// SPDX-License-Identifier: GPL-3.0-or-later
#include "proof.h"
#include <jni.h>
#include <exception>

namespace {
struct Utf {
    JNIEnv* env;
    jstring value;
    const char* text;
    Utf(JNIEnv* e, jstring v) : env(e), value(v), text(e->GetStringUTFChars(v, nullptr)) {}
    ~Utf() { if (text) env->ReleaseStringUTFChars(value, text); }
    Utf(const Utf&) = delete;
    Utf& operator=(const Utf&) = delete;
};
}

extern "C" JNIEXPORT jstring JNICALL
Java_org_pokopia_saveproof_ProbeActivity_nativeRun(JNIEnv* env, jclass, jstring directory, jstring stage) {
    if (!directory || !stage) {
        env->ThrowNew(env->FindClass("java/lang/IllegalArgumentException"), "Explicit synthetic directory and stage required");
        return nullptr;
    }
    try {
        const Utf root(env, directory);
        if (!root.text) return nullptr;
        const Utf mode(env, stage);
        if (!mode.text) return nullptr;
        const auto result = nxrt::android_save_proof::run(root.text, mode.text);
        return env->NewStringUTF(result.c_str());
    } catch (const std::exception& error) {
        env->ThrowNew(env->FindClass("java/lang/IllegalStateException"), error.what());
        return nullptr;
    }
}
