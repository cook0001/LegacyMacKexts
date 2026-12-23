// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "kepler_policy.hpp"

namespace kepler {

bool isSpeedChangeEvent(int event) noexcept {
	return event == kNotifyWillChangeSpeed || event == kNotifyDidChangeSpeed;
}

bool shouldSuppressDisplayChange(int event, bool isNvdaFramebuffer, const Config &cfg) noexcept {
	return cfg.speedFixEnabled && isNvdaFramebuffer && isSpeedChangeEvent(event);
}

bool shouldLogMilestone(uint64_t count) noexcept {
	if (count == 0)
		return false;

	uint64_t power = 1;
	while (power < count && power <= UINT64_MAX / 10)
		power *= 10;

	return count == power;
}

} // namespace kepler
