// SPDX-License-Identifier: GPL-3.0-or-later
#include "android_input.h"
#include <jni.h>

extern "C" JNIEXPORT void JNICALL
Java_org_pokopia_input_GamepadBridge_nativeInstall(JNIEnv*, jclass) {
    nxrt::android::install_input_source();
}
extern "C" JNIEXPORT jboolean JNICALL
Java_org_pokopia_input_GamepadBridge_nativeDevice(JNIEnv*, jclass, jint id, jboolean connected) {
    const auto source = nxrt::android::input_source();
    if (connected) return source->connect(id);
    source->disconnect(id);
    return true;
}
extern "C" JNIEXPORT jboolean JNICALL
Java_org_pokopia_input_GamepadBridge_nativeKey(JNIEnv*, jclass, jint id, jint code, jboolean down) {
    return nxrt::android::input_source()->key(id, code, down);
}
extern "C" JNIEXPORT jboolean JNICALL
Java_org_pokopia_input_GamepadBridge_nativeMotion(JNIEnv*, jclass, jint id, jfloat lx, jfloat ly,
        jfloat rx, jfloat ry, jfloat lt, jfloat rt, jfloat hx, jfloat hy) {
    return nxrt::android::input_source()->motion(id, {lx, ly, rx, ry, lt, rt, hx, hy});
}
extern "C" JNIEXPORT void JNICALL
Java_org_pokopia_input_GamepadBridge_nativeLifecycle(JNIEnv*, jclass, jboolean resumed, jboolean focused) {
    nxrt::android::input_source()->lifecycle(resumed, focused);
}
extern "C" JNIEXPORT void JNICALL
Java_org_pokopia_input_GamepadBridge_nativeClear(JNIEnv*, jclass) {
    nxrt::android::input_source()->clear();
}
