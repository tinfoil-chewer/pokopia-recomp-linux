// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "nxrt/process_exit.h"
#include <chrono>
#include <optional>

namespace nxrt::process_exit::detail {
using Clock = std::chrono::steady_clock;
class State {
public:
    explicit State(Clock::time_point (*now)() = Clock::now) : now_(now) {}
    void lock() { if (!reason_) locked_ = true; }
    void unlock() {
        locked_ = false;
        if (requested_ && !reason_) reason_ = Reason::Unlocked;
    }
    bool request_host() {
        if (requested_ || reason_) return false;
        requested_ = true;
        if (!locked_) {
            reason_ = Reason::HostRequest;
            return false;
        }
        deadline_ = now_() + std::chrono::seconds(15);
        return true;
    }
    void exit_guest() { if (!reason_) reason_ = Reason::Guest; }
    void poll() {
        if (deadline_ && !reason_ && now_() >= *deadline_) reason_ = Reason::Deadline;
    }
    std::optional<Clock::time_point> deadline() const { return deadline_; }
    std::optional<Reason> reason() const { return reason_; }
private:
    Clock::time_point (*now_)();
    bool locked_ = false, requested_ = false;
    std::optional<Clock::time_point> deadline_;
    std::optional<Reason> reason_;
};
} // namespace nxrt::process_exit::detail
