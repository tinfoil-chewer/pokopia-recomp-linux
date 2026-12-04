// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "nxrt/input_source.h"
#include <array>

namespace nxrt::android {

// Axis values after InputDevice.MotionRange normalization/dead-zone removal.
// Android Y is down; poll() converts it to Horizon's positive-up convention.
struct GamepadMotion {
    float lx = 0, ly = 0, rx = 0, ry = 0;
    float left_trigger = 0, right_trigger = 0;
    float hat_x = 0, hat_y = 0;
};

class AndroidInputSource final : public hid::InputSource {
public:
    hid::HidServicePolicy service_policy() const override { return hid::HidServicePolicy::FullKeyOnly; }
    bool connect(int32_t device_id);
    void disconnect(int32_t device_id);
    bool key(int32_t device_id, int32_t android_key_code, bool down);
    bool motion(int32_t device_id, const GamepadMotion& value);
    void lifecycle(bool resumed, bool focused);
    void clear();
    void poll(hid::InputSnapshot& out) override;

private:
    struct Device {
        int32_t id = -1;
        uint64_t keys = 0, motion_buttons = 0;
        hid::StickValue left, right;
    };
    Device* find(int32_t id);
    void neutralize();
    std::mutex mu_;
    std::array<Device, hid::kNpadPlayers> devices_;
    bool resumed_ = false, focused_ = false;
};

// JNI and synthetic injection use the same source, not a second controller state.
std::shared_ptr<AndroidInputSource> input_source();
void install_input_source();

}  // namespace nxrt::android
