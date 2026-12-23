// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef KEPLER_POLICY_HPP
#define KEPLER_POLICY_HPP

#include <stdint.h>

namespace kepler {

// IOFramebuffer notification indices from IOGraphics/IOFramebuffer.h
constexpr int kNotifyWillChangeSpeed = 9;
constexpr int kNotifyDidChangeSpeed = 10;

// Base IOFramebuffer subclass exported by NVDAResman.kext
constexpr const char *kNvdaClassName = "NVDA";

struct Config {
	bool speedFixEnabled;
	bool debugEnabled;
};

bool isSpeedChangeEvent(int event) noexcept;
bool shouldSuppressDisplayChange(int event, bool isNvdaFramebuffer, const Config &cfg) noexcept;
bool shouldLogMilestone(uint64_t count) noexcept;

} // namespace kepler

#endif // KEPLER_POLICY_HPP
