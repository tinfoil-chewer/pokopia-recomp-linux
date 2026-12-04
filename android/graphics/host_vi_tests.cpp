// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_vi.h"
#include "platform_window.h"
#include "nvn_app.h"
#include "nxrt/dispatch.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/nvn_backend.h"
#include "nxrt/services_api.h"
#include "test_framework.h"
#include <cstdlib>
#include <csignal>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

NXTEST_GROUP(android_host_vi)
namespace {
constexpr const char* initialize = "_ZN2nn2vi10InitializeEv";
constexpr const char* open_display = "_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE";
constexpr const char* create_layer = "_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE";
constexpr const char* native_window = "_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE";
constexpr const char* destroy_layer = "_ZN2nn2vi12DestroyLayerEPNS0_5LayerE";
constexpr const char* close_display = "_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE";
constexpr const char* finalize = "_ZN2nn2vi8FinalizeEv";
constexpr const char* vsync = "_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE";
constexpr const char* vrr = "_ZN2nn2vi23SetDisplayVrrCapabilityEPNS0_7DisplayEb";
constexpr const char* individual_displays = "_ZN2nn10streamplay24CreateIndividualDisplaysEi";
constexpr const char* individual_window = "_ZN2nn10streamplay21GetNativeWindowHandleENS0_7GuestIdE";
uint64_t call(const char* name, uint64_t a = 0, uint64_t b = 0) {
    Ctx context{};
    context.x[0] = a;
    context.x[1] = b;
    const auto function = nxrt::hle_lookup(name);
    if (!function) return UINT64_MAX;
    function(&context);
    return context.x[0];
}
bool call_traps(const char* name, uint64_t a = 0, uint64_t b = 0) {
    const auto child = fork();
    if (child < 0) return false;
    if (!child) {
        const rlimit no_core{0, 0};
        if (setrlimit(RLIMIT_CORE, &no_core) != 0) _exit(2);
        call(name, a, b);
        _exit(1);
    }
    int status = 0;
    return waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
}
struct Fixture {
    bool adopted = false;
    ~Fixture() {
        nxrt::android_gfx::revoke_host_vi_adapter();
        if (adopted) nxrt::kernel::main_thread_release();
        nxrt::kernel::kernel_reset();
        nxrt::mem::shutdown();
    }
};
}

NXTEST(controller_true_cannot_fabricate_backend_readiness_or_guest_writes) {
    Fixture fixture;
    REQUIRE(nxrt::mem::init());
    const auto output = nxrt::mem::alloc_kernel(4096);
    REQUIRE(output);
    uint64_t sentinel = 0x1234567890abcdef;
    REQUIRE(nxrt::mem::copy_to_guest(output, &sentinel, sizeof sentinel));
    std::string error;
    CHECK(!nxrt::android_gfx::install_host_vi_adapter({}, error));
    REQUIRE(nxrt::android_gfx::install_host_vi_adapter({[] { return true; },
        [](int32_t count) { return count == 2; }}, error));
    CHECK(!nxrt::android_gfx::install_host_vi_adapter({[] { return true; }}, error));
    CHECK(call_traps(initialize));
    CHECK(call_traps(vrr, 0, 1));
    CHECK(call_traps(individual_displays, 2));  // Idle policy alone cannot fabricate a backend.
    CHECK(call_traps(individual_window));
    CHECK(call_traps(individual_displays, 3));
    CHECK(call(open_display, output) == 0x272);
    uint64_t unchanged = 0;
    REQUIRE(nxrt::mem::copy_from_guest(output, &unchanged, sizeof unchanged));
    CHECK(unchanged == sentinel);
    nxrt::android_gfx::revoke_host_vi_adapter();
    CHECK(call_traps(initialize));
    CHECK(call_traps(individual_displays, 2));
    REQUIRE(nxrt::android_gfx::install_host_vi_adapter({[] { return true; }}, error));
    CHECK(call_traps(individual_displays, 2));  // An old thunk cannot retain the previous policy.
    CHECK(call_traps(individual_window));
}

NXTEST(upstream_display_clock_has_real_shared_waitable_handles_and_reset_isolation) {
    Fixture fixture;
    REQUIRE(nxrt::mem::init());
    REQUIRE(nxrt::kernel::main_thread_adopt(65536, "owned-vsync"));
    fixture.adopted = true;
    const auto first = nxrt::services::viapi::display_vsync_handle();
    const auto second = nxrt::services::viapi::display_vsync_handle();
    REQUIRE(first && second && first != second);
    auto one = nxrt::kernel::handle_as<nxrt::kernel::KEvent>(first);
    auto two = nxrt::kernel::handle_as<nxrt::kernel::KEvent>(second);
    REQUIRE(one && two);
    CHECK(one->state == two->state);
    CHECK(!one->writable && !two->writable);
    int32_t index = -1;
    CHECK(nxrt::kernel::wait_synchronization(&first, 1, 500000000, &index) == 0);
    CHECK(index == 0);
    one->state->signaled.store(false);
    CHECK(nxrt::kernel::wait_synchronization(&second, 1, 500000000, &index) == 0);
    nxrt::services::viapi::reset_display_vsync();
    one->state->signaled.store(false);
    const auto third = nxrt::services::viapi::display_vsync_handle();
    auto next = nxrt::kernel::handle_as<nxrt::kernel::KEvent>(third);
    REQUIRE(next);
    CHECK(next->state != one->state);
    CHECK(nxrt::kernel::wait_synchronization(&third, 1, 500000000, &index) == 0);
    CHECK(!one->signaled());
    nxrt::kernel::handle_close(first);
    nxrt::kernel::handle_close(second);
    nxrt::kernel::handle_close(third);
}

NXTEST(real_retained_backend_checked_outputs_and_lifecycle_revocation) {
    if (!std::getenv("VK_DRIVER_FILES") || !std::getenv("NXRT_NVN_SHADER_CACHE")) {
        nxtest::skip("explicit software ICD and owned empty cache required");
        return;
    }
    Fixture fixture;
    REQUIRE(nxrt::mem::init());
    const auto output = nxrt::mem::alloc_kernel(4096);
    REQUIRE(output);
    bool controller_ready = false;
    bool idle_policy = true;
    std::string error;
    REQUIRE(nxrt::android_gfx::install_host_vi_adapter({[&] { return controller_ready; },
        [&](int32_t count) { return idle_policy && count == 2; }}, error));
    REQUIRE(nxrt::android_gfx::attach_test_surface(32, 16, &error));
    nvnapp::App app;
    nvnapp::App::Opts options;
    options.width = 32;
    options.height = 16;
    options.headless = false;
    REQUIRE(app.init(options));
    REQUIRE(app.dev->properties().deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU);
    CHECK(nxrt::nvn::backend_can_present());
    CHECK(call_traps(individual_displays, 2));
    CHECK(call(open_display, output) == 0x272);
    controller_ready = true;
    CHECK(call_traps(individual_displays, 2));
    REQUIRE(call(initialize) == 0);
    idle_policy = false;
    CHECK(call_traps(individual_displays, 2));
    idle_policy = true;
    CHECK(call_traps(individual_displays, 3));
    CHECK(call_traps(individual_displays, UINT32_MAX));
    const auto declarations = nxrt::nvn::backend_stats();
    CHECK(call(individual_displays, 2) == 2);  // Void-style declaration preserves x0, not a synthetic Result.
    CHECK(call(individual_displays, 2) == 2);
    CHECK(call_traps(individual_window));  // No live display/layer to borrow yet.
    const auto after_declarations = nxrt::nvn::backend_stats();
    CHECK(after_declarations.draws == declarations.draws);
    CHECK(after_declarations.dispatches == declarations.dispatches);
    CHECK(after_declarations.unsupported_ops == declarations.unsupported_ops);
    CHECK(call(open_display, 1) == 0x272);
    uint64_t host_canary = 0x1234567890abcdef;
    CHECK(call(open_display, reinterpret_cast<uint64_t>(&host_canary)) == 0x272);
    CHECK(host_canary == 0x1234567890abcdef);
    REQUIRE(nxrt::mem::protect(output, 4096, nxrt::mem::Prot::R));
    CHECK(call(open_display, output) == 0x272);
    REQUIRE(nxrt::mem::protect(output, 4096, nxrt::mem::Prot::RW));
    REQUIRE(call(open_display, output) == 0);
    CHECK(call(open_display, output) == 0x272);
    uint64_t display = 0, layer = 0, window = 0;
    REQUIRE(nxrt::mem::copy_from_guest(output, &display, sizeof display));
    CHECK(display != 0);
    const auto swapchain = app.rend->swapchain();
    const auto requested_mode = app.rend->requested_present_mode();
    const auto actual_mode = app.rend->present_mode();
    const auto errors = nxrt::log_count(nxrt::LogLevel::Error);
    // This SDK API is void: returning without a trap is the success condition, not x0.
    call(vrr, display, 1);
    call(vrr, display, 0);
    CHECK(nxrt::log_count(nxrt::LogLevel::Error) == errors);
    CHECK(app.rend->swapchain() == swapchain);
    CHECK(app.rend->requested_present_mode() == requested_mode);
    CHECK(app.rend->present_mode() == actual_mode);
    CHECK(nxrt::nvn::backend_can_present());
    CHECK(call(create_layer, output + 8, display + 16) == 0x272);
    REQUIRE(call(create_layer, output + 8, display) == 0);
    CHECK(call(create_layer, output + 8, display) == 0x272);
    REQUIRE(nxrt::mem::copy_from_guest(output + 8, &layer, sizeof layer));
    REQUIRE(call(native_window, output + 16, layer) == 0);
    REQUIRE(nxrt::mem::copy_from_guest(output + 16, &window, sizeof window));
    CHECK(window && window != display && window != layer);
    CHECK(call_traps(individual_window));  // A new layer invalidates an earlier declaration.
    CHECK(call(individual_displays, 2) == 2);
    CHECK(call(individual_window) == window);
    CHECK(call(individual_window) == window);
    CHECK(call_traps(individual_window, 1));
    CHECK(call_traps(individual_window, 0x100));  // Do not widen zero to the SDK's low-byte aliases.
    idle_policy = false;
    CHECK(call_traps(individual_window));
    idle_policy = true;
    NVNwindowBuilder builder{};
    app.api.nvnWindowBuilderSetDevice(&builder, app.device.get());
    app.api.nvnWindowBuilderSetDefaults(&builder);
    auto* borrowed = reinterpret_cast<void*>(window);
    app.api.nvnWindowBuilderSetNativeWindow(&builder, borrowed);
    CHECK(app.api.nvnWindowBuilderGetNativeWindow(&builder) == borrowed);
    NVNtexture* images[]{app.window_textures.front()->obj.get()};
    app.api.nvnWindowBuilderSetTextures(&builder, 1, images);
    NVNwindow owned_window{};
    REQUIRE(app.api.nvnWindowInitialize(&owned_window, &builder));
    CHECK(app.api.nvnWindowGetNativeWindow(&owned_window) == borrowed);
    app.api.nvnWindowFinalize(&owned_window);
    CHECK(call(close_display, display) == 0x272);
    CHECK(call(vsync, output + 32, display) == 0x272);  // Unknown SDK layout remains closed.
    controller_ready = false;
    CHECK(call_traps(individual_displays, 2));
    CHECK(call_traps(individual_window));
    CHECK(call(native_window, output + 16, layer) == 0x272);
    controller_ready = true;
    CHECK(call(destroy_layer, layer) == 0);
    CHECK(call_traps(individual_window));
    REQUIRE(call(create_layer, output + 8, display) == 0);
    CHECK(call_traps(individual_window));  // Reusing token storage does not revive its declaration.
    CHECK(call(individual_displays, 2) == 2);
    CHECK(call(individual_window) == window);
    CHECK(call(destroy_layer, layer) == 0);
    CHECK(call(native_window, output + 16, layer) == 0x272);
    CHECK(call(close_display, display) == 0);
    CHECK(call(finalize) == 0);
    CHECK(call_traps(individual_displays, 2));
    CHECK(call_traps(individual_window));
    CHECK(app.validation().errors == 0 && app.validation().warnings == 0);
    nxrt::android_gfx::revoke_host_vi_adapter();
    CHECK(call_traps(individual_displays, 2));
    CHECK(call_traps(individual_window));
    CHECK(call(open_display, output) == 0x272);
    app.shutdown();
    REQUIRE(nxrt::android_gfx::detach_window(&error));
}
