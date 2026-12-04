// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <cstdint>
#include <string>

// UI calls submit only; all acknowledgement and guest-memory inspection is on the controller.
void fixture_host_state(bool resumed, bool focused, bool surface);
void fixture_publish(const std::string& text);
std::string fixture_status();
bool fixture_enable_policy();
bool fixture_lifecycle_cycle(uint64_t counter, uint64_t stop, bool automated,
                             std::string& evidence, uint64_t& preserved);
