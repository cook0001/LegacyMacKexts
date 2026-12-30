// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef AIRPLAY_POLICY_HPP
#define AIRPLAY_POLICY_HPP

#include <stddef.h>
#include <stdint.h>

namespace airplay {

constexpr size_t kMaxModelLength = 31;

bool isValidSpoofModel(const char *model) noexcept;
bool isAirPlayReceiverProcess(const char *procName) noexcept;
bool isT2ModelIdentifier(const char *model) noexcept;

// Prefers the IODeviceTree root model string (the source of hw.model) and falls
// back to Lilu's BaseDeviceInfo modelIdentifier when the DeviceTree value is empty.
const char *selectHostModel(const char *dtModel, const char *liluModel) noexcept;

// Returns the form-factor-matched supported model string for a blocklisted Mac,
// or nullptr if the host model should remain untouched (already supported,
// unknown, or T2 without allowT2).
const char *resolveSpoofModel(const char *realModel, bool hasBridgeModel, bool allowT2) noexcept;

// Milestone throttle for debug logging: logs 1..10, 20, 50, 100, and every 500 thereafter.
bool shouldLogMilestone(uint64_t count) noexcept;

} // namespace airplay

#endif // AIRPLAY_POLICY_HPP
