// SPDX-License-Identifier: GPL-3.0-or-later
// Checked opt-in adaptation of runtime/src/core/switch2.cpp's host NVN VI hooks.
#include "host_vi.h"
#include "nxrt/dispatch.h"
#include "nxrt/extras.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/module.h"
#include "nxrt/nvn_backend.h"
#include "nxrt/services_api.h"
#include <array>
#include <mutex>
#include <optional>
#include <utility>

namespace nxrt::android_gfx {
namespace {
constexpr uint32_t failed = 0x272;  // Upstream VI OperationFailed.
struct State {
    std::mutex mutex;
    HostViOptions options;
    bool installed = false, initialized = false, display = false, layer = false;
    bool vrr_capability = false;
    std::optional<int32_t> individual_display_count;
    alignas(16) std::array<uint8_t, 0x100> display_token{}, layer_token{}, window_token{};
};
State& state() {
    static State value;
    return value;
}
uint64_t token(const std::array<uint8_t, 0x100>& value) {
    return reinterpret_cast<uint64_t>(value.data());
}
bool ready(State& s) {
    return s.installed && s.options.controller_ready && s.options.controller_ready() && nvn::backend_can_present();
}
void result(Ctx* c, bool success, const char* operation) {
    if (!success) NXLOG_E("android.vi", "%s refused: backend/controller, object or checked guest output unavailable", operation);
    c->x[0] = success ? 0 : failed;
}
void initialize(Ctx* c) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    if (!ready(s)) trap("void nn::vi::Initialize requires live host NVN and retained controller", c->fn);
    s.initialized = true;
    s.individual_display_count.reset();
    c->x[0] = 0;
}
void finalize(Ctx* c) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    const bool success = s.installed && s.initialized && !s.display && !s.layer;
    if (!success) trap("void nn::vi::Finalize requires closed host display and layer", c->fn);
    s.initialized = false;
    s.individual_display_count.reset();
    c->x[0] = 0;
}
void open_display(Ctx* c) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    const auto value = token(s.display_token);
    const bool success = ready(s) && s.initialized && !s.display &&
        mem::copy_to_guest(c->x[0], &value, sizeof value);
    if (success) {
        s.display = true;
        s.vrr_capability = false;
    }
    result(c, success, "OpenDefaultDisplay");
}
void close_display(Ctx* c) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    const bool success = s.installed && s.initialized && s.display && !s.layer &&
        c->x[0] == token(s.display_token);
    if (success) {
        s.display = false;
        s.vrr_capability = false;
        s.individual_display_count.reset();
    }
    result(c, success, "CloseDisplay");
}
void create_layer(Ctx* c) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    const auto value = token(s.layer_token);
    const bool success = ready(s) && s.initialized && s.display && !s.layer &&
        c->x[1] == token(s.display_token) && mem::copy_to_guest(c->x[0], &value, sizeof value);
    if (success) {
        s.layer = true;
        s.individual_display_count.reset();
    }
    result(c, success, "CreateLayer");
}
void destroy_layer(Ctx* c) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    const bool success = s.installed && s.initialized && s.layer && c->x[0] == token(s.layer_token);
    if (success) {
        s.layer = false;
        s.individual_display_count.reset();
    }
    result(c, success, "DestroyLayer");
}
void native_window(Ctx* c) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    const auto value = token(s.window_token);
    const bool success = ready(s) && s.initialized && s.layer &&
        c->x[1] == token(s.layer_token) && mem::copy_to_guest(c->x[0], &value, sizeof value);
    result(c, success, "GetNativeWindow");
}
void display_vrr(Ctx* c) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    const bool present = ready(s);
    const bool display = s.initialized && s.display && c->x[0] == token(s.display_token);
    if (!present || !display) {
        NXLOG_E("android.vi", "SetDisplayVrrCapability: ready=%u display=%u requested=%llu",
                present ? 1u : 0u, display ? 1u : 0u, static_cast<unsigned long long>(c->x[1]));
        trap("void nn::vi::SetDisplayVrrCapability requires live host display", c->fn);
    }
    // The pinned SDK masks bit 0 and declares a refresh capability; upstream host VI accepts it.
    s.vrr_capability = (c->x[1] & 1) != 0;
    NXLOG_I("android.vi", "virtual display VRR capability declaration=%u; physical refresh/features/present mode unchanged",
            s.vrr_capability ? 1u : 0u);
}
void luminance(Ctx* c, bool extended) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    const bool success = ready(s) && s.initialized && s.layer && c->x[0] == token(s.layer_token);
    if (success) extras::hdr_note_layer_luminance(extended, static_cast<uint16_t>(c->x[1]), static_cast<uint16_t>(c->x[2]));
    result(c, success, "SetLayerLuminanceMetadata");
}
void extended_luminance(Ctx* c) { luminance(c, true); }
void standard_luminance(Ctx* c) { luminance(c, false); }

void display_vsync(Ctx* c) {
    NXLOG_E("android.vi", "GetDisplayVsyncEvent refused: SDK SystemEvent layout/attachment not verified");
    c->x[0] = failed;
}

void individual_displays(Ctx* c) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    const int32_t count = static_cast<int32_t>(static_cast<uint32_t>(c->x[0]));
    const bool idle = s.installed && s.options.idle_individual_displays_allowed &&
        s.options.idle_individual_displays_allowed(count);
    if (!idle || !s.initialized || !ready(s)) {
        NXLOG_E("android.vi", "CreateIndividualDisplays refused: idle_policy=%u initialized=%u count=%d",
                idle ? 1u : 0u, s.initialized ? 1u : 0u, count);
        trap("nn::streamplay::CreateIndividualDisplays requires explicit idle policy and live host VI", c->fn);
    }
    // Upstream replaces the outer call; never enter console VI/resource-manager initialization.
    s.individual_display_count = count;
    NXLOG_I("android.vi", "CreateIndividualDisplays(%d): idle host-NVN declaration only; no console driver, guest displays or streaming",
            count);
}

void individual_native_window(Ctx* c) {
    auto& s = state();
    std::lock_guard lock(s.mutex);
    // The pinned SDK masks the low byte, but only canonical selector zero is established here.
    const uint32_t guest = static_cast<uint32_t>(c->x[0]);
    const bool idle = s.installed && s.individual_display_count &&
        s.options.idle_individual_displays_allowed &&
        s.options.idle_individual_displays_allowed(*s.individual_display_count);
    if (guest != 0 || !idle || !s.initialized || !s.display || !s.layer || !ready(s)) {
        NXLOG_E("android.vi", "streamplay GetNativeWindowHandle refused: selector=%u idle_declaration=%u display=%u layer=%u",
                guest, idle ? 1u : 0u, s.display ? 1u : 0u, s.layer ? 1u : 0u);
        trap("streamplay GetNativeWindowHandle requires selector zero and a live borrowed idle host window", c->fn);
    }
    c->x[0] = token(s.window_token);
    NXLOG_I("android.vi", "streamplay GetNativeWindowHandle(0): borrowed existing host VI/NVN token; no guest window or stream");
}
}

bool install_host_vi_adapter(HostViOptions options, std::string& error) {
    error.clear();
    auto& s = state();
    std::lock_guard lock(s.mutex);
    if (s.installed || !options.controller_ready) {
        error = "host VI requires one lifetime owner and retained-controller readiness";
        NXLOG_E("android.vi", "%s", error.c_str());
        return false;
    }
    s.options = std::move(options);
    s.installed = true;
    struct { const char* name; HleFn function; } const hooks[] = {
        {"_ZN2nn2vi10InitializeEv", initialize},
        {"_ZN2nn2vi8FinalizeEv", finalize},
        {"_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", open_display},
        {"_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE", close_display},
        {"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", create_layer},
        {"_ZN2nn2vi12DestroyLayerEPNS0_5LayerE", destroy_layer},
        {"_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", native_window},
        {"_ZN2nn2vi23SetDisplayVrrCapabilityEPNS0_7DisplayEb", display_vrr},
        {"_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE", display_vsync},
        {"_ZN2nn2vi52SetLayerNextHdrExtendedContentLuminanceRangeMetadataEPNS0_5LayerEtt", extended_luminance},
        {"_ZN2nn2vi52SetLayerNextHdrStandardContentLuminanceRangeMetadataEPNS0_5LayerEtt", standard_luminance},
    };
    for (const auto& hook : hooks) {
        hle_register(hook.name, hook.function);
        module_override_symbol(hook.name);
    }
    if (s.options.idle_individual_displays_allowed) {
        constexpr const char* name = "_ZN2nn10streamplay24CreateIndividualDisplaysEi";
        hle_register(name, individual_displays);
        module_override_symbol(name);
        constexpr const char* window = "_ZN2nn10streamplay21GetNativeWindowHandleENS0_7GuestIdE";
        hle_register(window, individual_native_window);
        module_override_symbol(window);
    }
    NXLOG_I("android.vi", "explicit upstream host-NVN VI adapter installed; no guest gsv/nvdrv emulation");
    return true;
}

void revoke_host_vi_adapter() {
    auto& s = state();
    {
        std::lock_guard lock(s.mutex);
        s.installed = s.initialized = s.display = s.layer = false;
        s.vrr_capability = false;
        s.individual_display_count.reset();
        s.options = {};
    }
    services::viapi::reset_display_vsync();
}
}
