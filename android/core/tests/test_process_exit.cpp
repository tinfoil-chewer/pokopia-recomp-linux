// SPDX-License-Identifier: GPL-3.0-or-later
#include "nxrt/ipc.h"
#include "nxrt/kernel.h"
#include "nxrt/lifecycle.h"
#include "nxrt/process_exit.h"
#include "nxrt/services.h"
#include "nxrt/svc.h"
#include "../../../runtime/src/core/process_exit_state.h"
#include "../../../runtime/tests/test_framework.h"
#include <chrono>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <sys/resource.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

NXTEST_GROUP(process_exit)
namespace {
namespace pe = nxrt::process_exit;
using Clock = pe::detail::Clock;
Clock::time_point test_time;
Clock::time_point now() { return test_time; }
void terminate(pe::Reason reason, void*) { std::_Exit(80 + static_cast<int>(reason)); }
void prepare(pe::Reason, void*) { for (;;) pause(); }
[[noreturn]] void bad() { std::_Exit(200); }
uint32_t call(const std::shared_ptr<nxrt::ipc::Service>& service, uint32_t command,
              nxrt::ipc::Response& response) {
    if (!service) bad();
    nxrt::ipc::Request request;
    request.cmd = command;
    return service->handle(request, response);
}
auto object(const std::shared_ptr<nxrt::ipc::Service>& service, uint32_t command) {
    nxrt::ipc::Response response;
    if (call(service, command, response) || response.out_objects.size() != 1) bad();
    return response.out_objects[0];
}
void success(const std::shared_ptr<nxrt::ipc::Service>& service, uint32_t command) {
    nxrt::ipc::Response response;
    if (call(service, command, response)) bad();
}
auto proxy() {
    nxrt::services::register_am();
    return object(nxrt::ipc::make_service("appletOE"), 0);
}
void install() {
    if (!pe::install({terminate, prepare, nullptr})) bad();
}
void isolated(void (*body)(), pe::Reason expected, bool deadline = false) {
    const auto start = Clock::now();
    const auto child = fork();
    REQUIRE(child >= 0);
    if (!child) {
        rlimit limit{0, 0};
        if (setrlimit(RLIMIT_CORE, &limit)) bad();
        body();
        bad();
    }
    int status = 0;
    bool reaped = false;
    while (Clock::now() - start < std::chrono::seconds(deadline ? 20 : 5)) {
        const auto result = waitpid(child, &status, WNOHANG);
        if (result == child) { reaped = true; break; }
        if (result < 0 && errno != EINTR) {
            CHECK_MSG(false, "waitpid failed; refusing to signal an unowned PID");
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!reaped) {
        kill(child, SIGKILL);
        waitpid(child, &status, 0);
    }
    CHECK_MSG(reaped, "owned child did not terminate within the exit bound");
    CHECK(WIFEXITED(status));
    if (WIFEXITED(status)) CHECK_EQ(WEXITSTATUS(status), 80 + static_cast<int>(expected));
    if (deadline) CHECK(Clock::now() - start >= std::chrono::seconds(15));
}
}

NXTEST(no_request_never_exits_and_request_before_lock_is_irreversible) {
    test_time = {};
    pe::detail::State state(now);
    state.lock();
    test_time += std::chrono::hours(1);
    state.poll();
    state.unlock();
    CHECK(!state.reason());
    CHECK(!state.request_host());
    state.lock();
    CHECK(state.reason() == pe::Reason::HostRequest);
}
NXTEST(repeated_requests_and_relocking_cannot_extend_exact_deadline) {
    test_time = {};
    pe::detail::State state(now);
    state.lock();
    CHECK(state.request_host());
    test_time += std::chrono::seconds(14);
    CHECK(!state.request_host());
    state.lock();
    test_time += std::chrono::seconds(1) - std::chrono::nanoseconds(1);
    state.poll();
    CHECK(!state.reason());
    test_time += std::chrono::nanoseconds(1);
    state.poll();
    CHECK(state.reason() == pe::Reason::Deadline);
}
NXTEST(unlock_and_voluntary_exit_end_pending_grace_period) {
    test_time = {};
    pe::detail::State unlock(now), voluntary(now);
    unlock.lock();
    voluntary.lock();
    CHECK(unlock.request_host());
    CHECK(voluntary.request_host());
    unlock.unlock();
    voluntary.exit_guest();
    CHECK(unlock.reason() == pe::Reason::Unlocked);
    CHECK(voluntary.reason() == pe::Reason::Guest);
}
NXTEST(no_provider_keeps_all_exit_routes_unavailable) {
    CHECK_EQ(pe::lock(), nxrt::kernel::kNotImplemented);
    CHECK_EQ(pe::unlock(), nxrt::kernel::kNotImplemented);
    CHECK_EQ(pe::request_host_exit(), nxrt::kernel::kNotImplemented);
    CHECK_EQ(pe::exit_guest(), nxrt::kernel::kNotImplemented);
    nxrt::svc_init();
    CHECK(nxrt::svc_handler(0x07) == nullptr);
}
NXTEST(real_applet_message_once_then_unlock_terminates_process) {
    isolated([] {
        install();
        const auto app = proxy();
        const auto controller = object(app, 1), getter = object(app, 0);
        nxrt::ipc::Response response;
        if (call(getter, 1, response)) bad(); // initial FocusStateChanged
        success(controller, 1);
        if (pe::request_host_exit() || pe::request_host_exit()) bad();
        response = {};
        if (call(getter, 1, response) || response.out.size() != 4) bad();
        uint32_t message = 0;
        std::memcpy(&message, response.out.data(), sizeof message);
        if (message != 4) bad();
        response = {};
        if (call(getter, 1, response) != 0x680) bad();
        success(controller, 2);
        for (;;) pause();
    }, pe::Reason::Unlocked);
}
NXTEST(real_am_exit_bypasses_host_lock) {
    isolated([] {
        install();
        const auto controller = object(proxy(), 1);
        success(controller, 1);
        if (pe::request_host_exit()) bad();
        success(controller, 0);
        bad();
    }, pe::Reason::Guest);
}
NXTEST(real_exit_process_svc_bypasses_host_lock) {
    isolated([] {
        install();
        nxrt::svc_init();
        if (pe::lock() || pe::request_host_exit()) bad();
        Ctx context{};
        nxrt::svc_dispatch(&context, 0x07);
        bad();
    }, pe::Reason::Guest);
}
NXTEST(real_watchdog_terminates_blocked_suspended_process_after_fifteen_seconds) {
    isolated([] {
        install();
        if (pe::lock() || pe::request_host_exit()) bad();
        nxrt::lifecycle::set_suspended(true);
        for (;;) pause();
    }, pe::Reason::Deadline, true);
}
