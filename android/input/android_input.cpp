// SPDX-License-Identifier: GPL-3.0-or-later
#include "android_input.h"
#include <algorithm>
#include <cmath>

namespace nxrt::android {
namespace {
uint64_t key_button(int32_t code) {
    using namespace hid;
    // KeyEvent's stable public key codes; face buttons map by position (Xbox -> Switch).
    switch (code) {
        case 96: return btn(kBtnB);       // BUTTON_A: south
        case 97: return btn(kBtnA);       // BUTTON_B: east
        case 99: return btn(kBtnY);       // BUTTON_X: west
        case 100: return btn(kBtnX);      // BUTTON_Y: north
        case 102: return btn(kBtnL);
        case 103: return btn(kBtnR);
        case 104: return btn(kBtnZL);
        case 105: return btn(kBtnZR);
        case 106: return btn(kBtnStickL);
        case 107: return btn(kBtnStickR);
        case 108: return btn(kBtnPlus);
        case 109: return btn(kBtnMinus);
        case 19: return btn(kBtnUp);
        case 20: return btn(kBtnDown);
        case 21: return btn(kBtnLeft);
        case 22: return btn(kBtnRight);
        default: return 0;
    }
}
float finite_axis(float value) {
    return std::isfinite(value) ? std::clamp(value, -1.0f, 1.0f) : 0.0f;
}
int32_t stick(float value) {
    return static_cast<int32_t>(std::lround(finite_axis(value) * 32767.0f));
}
}  // namespace

AndroidInputSource::Device* AndroidInputSource::find(int32_t id) {
    if (id < 0) return nullptr;
    for (auto& device : devices_)
        if (device.id == id) return &device;
    return nullptr;
}

bool AndroidInputSource::connect(int32_t id) {
    if (id < 0) return false;
    std::lock_guard lock(mu_);
    if (find(id)) return true;
    for (auto& device : devices_) {
        if (device.id < 0) {
            device = Device{};
            device.id = id;
            return true;
        }
    }
    return false;
}

void AndroidInputSource::disconnect(int32_t id) {
    std::lock_guard lock(mu_);
    if (auto* device = find(id)) *device = Device{};
}

bool AndroidInputSource::key(int32_t id, int32_t code, bool down) {
    const uint64_t button = key_button(code);
    if (!button) return false;
    std::lock_guard lock(mu_);
    auto* device = find(id);
    if (!device) return false;
    if (resumed_ && focused_) {
        if (down) device->keys |= button;
        else device->keys &= ~button;
    }
    return true;
}

bool AndroidInputSource::motion(int32_t id, const GamepadMotion& v) {
    using namespace hid;
    std::lock_guard lock(mu_);
    auto* device = find(id);
    if (!device) return false;
    if (!resumed_ || !focused_) return true;
    device->left = {stick(v.lx), -stick(v.ly)};
    device->right = {stick(v.rx), -stick(v.ry)};
    uint64_t buttons = 0;
    if (finite_axis(v.left_trigger) > 0.5f) buttons |= btn(kBtnZL);
    if (finite_axis(v.right_trigger) > 0.5f) buttons |= btn(kBtnZR);
    if (finite_axis(v.hat_x) < -0.5f) buttons |= btn(kBtnLeft);
    if (finite_axis(v.hat_x) > 0.5f) buttons |= btn(kBtnRight);
    if (finite_axis(v.hat_y) < -0.5f) buttons |= btn(kBtnUp);
    if (finite_axis(v.hat_y) > 0.5f) buttons |= btn(kBtnDown);
    device->motion_buttons = buttons;
    return true;
}

void AndroidInputSource::neutralize() {
    for (auto& device : devices_) {
        const int32_t id = device.id;
        device = Device{};
        device.id = id;
    }
}

void AndroidInputSource::lifecycle(bool resumed, bool focused) {
    std::lock_guard lock(mu_);
    if (!resumed || !focused) neutralize();
    resumed_ = resumed;
    focused_ = focused;
}

void AndroidInputSource::clear() {
    std::lock_guard lock(mu_);
    devices_ = {};
    resumed_ = focused_ = false;
}

void AndroidInputSource::poll(hid::InputSnapshot& out) {
    std::lock_guard lock(mu_);
    out = {};
    for (size_t slot = 0; slot < devices_.size(); ++slot) {
        const auto& device = devices_[slot];
        auto& pad = out.npad[slot];
        pad.six_axis_connected = false;
        pad.style = hid::NpadStyle::FullKey;
        pad.connected = device.id >= 0 && resumed_ && focused_;
        if (pad.connected) {
            pad.buttons = device.keys | device.motion_buttons;
            pad.left = device.left;
            pad.right = device.right;
        }
    }
}

std::shared_ptr<AndroidInputSource> input_source() {
    static auto source = std::make_shared<AndroidInputSource>();
    return source;
}

void install_input_source() {
    hid::set_input_source(input_source());
}
}  // namespace nxrt::android
