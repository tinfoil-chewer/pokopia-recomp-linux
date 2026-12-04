// SPDX-License-Identifier: GPL-3.0-or-later
#include "window_handoff.h"
#include <chrono>
#include <limits>
#include <stdexcept>
#include <utility>

namespace nxrt::external {
namespace {
uint64_t next(uint64_t value) {
    if (value == std::numeric_limits<uint64_t>::max())
        throw std::overflow_error("native-window generation exhausted");
    return value + 1;
}
}
uint64_t WindowMailbox::claim() {
    NativeWindow released;
    uint64_t owner;
    {
        std::lock_guard lock(mutex_);
        owner = next(next_owner_);
        const auto generation = next(requested_.generation);
        released = std::move(requested_.window);
        next_owner_ = owner;
        requested_ = {owner, generation, {}, false, false};
        ready_ = false;
    }
    changed_.notify_all();
    return owner;
}
bool WindowMailbox::publish(uint64_t owner, NativeWindow window, bool resumed, bool focused) {
    NativeWindow released;
    {
        std::lock_guard lock(mutex_);
        if (!owner || requested_.owner != owner) return false;
        const auto generation = next(requested_.generation);
        released = std::move(requested_.window);
        requested_ = {owner, generation, std::move(window), resumed, focused};
        ready_ = false;
    }
    changed_.notify_all();
    return true;
}
bool WindowMailbox::close(uint64_t owner) {
    NativeWindow released;
    {
        std::lock_guard lock(mutex_);
        if (!owner || requested_.owner != owner) return false;
        const auto generation = next(requested_.generation);
        released = std::move(requested_.window);
        requested_ = {0, generation, {}, false, false};
        ready_ = false;
    }
    changed_.notify_all();
    return true;
}
WindowRequest WindowMailbox::snapshot() const {
    std::lock_guard lock(mutex_);
    return requested_;
}
WindowRequest WindowMailbox::wait(uint64_t observed, uint32_t timeout_ms) {
    std::unique_lock lock(mutex_);
    changed_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                      [&] { return requested_.generation != observed; });
    return requested_;
}
WindowStatus WindowMailbox::status() const {
    std::lock_guard lock(mutex_);
    return {requested_.generation, acknowledged_, requested_.active(),
            ready_ && requested_.active() && acknowledged_ == requested_.generation};
}
bool WindowMailbox::current(const WindowRequest& request) const {
    std::lock_guard lock(mutex_);
    return requested_.owner == request.owner && requested_.generation == request.generation
        && requested_.window == request.window && requested_.resumed == request.resumed && requested_.focused == request.focused;
}
bool WindowMailbox::begin(const WindowRequest& request) {
    std::lock_guard lock(mutex_);
    if (requested_.owner != request.owner || requested_.generation != request.generation
        || requested_.window != request.window || requested_.resumed != request.resumed || requested_.focused != request.focused)
        return false;
    ready_ = false;
    return true;
}
bool WindowMailbox::acknowledge(const WindowRequest& request) {
    std::lock_guard lock(mutex_);
    if (requested_.owner != request.owner || requested_.generation != request.generation || !requested_.active())
        return false;
    acknowledged_ = request.generation;
    ready_ = true;
    return true;
}
}
