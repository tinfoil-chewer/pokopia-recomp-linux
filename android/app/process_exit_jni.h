// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <jni.h>

namespace nxrt::android {
// Activity class must provide static finishForNativeExit(): void.
bool install_process_exit(JNIEnv* env, jclass activity_class);
}
