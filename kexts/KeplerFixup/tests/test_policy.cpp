// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "kepler_policy.hpp"

namespace {

int failures = 0;

void expect(bool cond, const char *msg) {
	if (!cond) {
		fprintf(stderr, "FAIL: %s\n", msg);
		++failures;
	}
}

void testSpeedChangeEvents() {
	expect(kepler::isSpeedChangeEvent(kepler::kNotifyWillChangeSpeed), "event 9 is speed change");
	expect(kepler::isSpeedChangeEvent(kepler::kNotifyDidChangeSpeed), "event 10 is speed change");

	const int nonSpeedEvents[] = {
		INT_MIN, -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 11, 12, 40, 90, 100, INT_MAX
	};
	for (int ev : nonSpeedEvents) {
		expect(!kepler::isSpeedChangeEvent(ev), "non-speed event must not match");
	}
}

void testSuppressionPolicy() {
	const kepler::Config enabled { true, false };
	const kepler::Config enabledDbg { true, true };
	const kepler::Config disabled { false, true };

	expect(kepler::shouldSuppressDisplayChange(9, true, enabled), "NVDA event 9 suppressed when enabled");
	expect(kepler::shouldSuppressDisplayChange(10, true, enabled), "NVDA event 10 suppressed when enabled");
	expect(kepler::shouldSuppressDisplayChange(9, true, enabledDbg), "debug flag does not alter suppression");
	expect(kepler::shouldSuppressDisplayChange(10, true, enabledDbg), "debug flag does not alter event 10");

	expect(!kepler::shouldSuppressDisplayChange(9, false, enabled), "non-NVDA event 9 must pass through");
	expect(!kepler::shouldSuppressDisplayChange(10, false, enabled), "non-NVDA event 10 must pass through");

	expect(!kepler::shouldSuppressDisplayChange(1, true, enabled), "NVDA display connect/disconnect must pass through");
	expect(!kepler::shouldSuppressDisplayChange(3, true, enabled), "NVDA will-sleep must pass through");
	expect(!kepler::shouldSuppressDisplayChange(4, true, enabled), "NVDA did-wake must pass through");
	expect(!kepler::shouldSuppressDisplayChange(40, true, enabled), "NVDA event 40 must pass through");

	expect(!kepler::shouldSuppressDisplayChange(9, true, disabled), "disabled config must pass event 9 through");
	expect(!kepler::shouldSuppressDisplayChange(10, true, disabled), "disabled config must pass event 10 through");
}

void testMilestoneThrottling() {
	expect(!kepler::shouldLogMilestone(0), "count 0 is not a milestone");
	expect(kepler::shouldLogMilestone(1), "count 1 is a milestone");
	expect(!kepler::shouldLogMilestone(2), "count 2 is not a milestone");
	expect(!kepler::shouldLogMilestone(9), "count 9 is not a milestone");
	expect(kepler::shouldLogMilestone(10), "count 10 is a milestone");
	expect(!kepler::shouldLogMilestone(11), "count 11 is not a milestone");
	expect(!kepler::shouldLogMilestone(99), "count 99 is not a milestone");
	expect(kepler::shouldLogMilestone(100), "count 100 is a milestone");
	expect(!kepler::shouldLogMilestone(101), "count 101 is not a milestone");
	expect(kepler::shouldLogMilestone(1000), "count 1000 is a milestone");
	expect(kepler::shouldLogMilestone(1000000000ULL), "10^9 is a milestone");
	expect(kepler::shouldLogMilestone(1000000000000000000ULL), "10^18 is a milestone");
	expect(kepler::shouldLogMilestone(10000000000000000000ULL), "10^19 is a milestone");
	expect(!kepler::shouldLogMilestone(10000000000000000001ULL), "10^19 + 1 is not a milestone");
	expect(!kepler::shouldLogMilestone(UINT64_MAX), "UINT64_MAX must not overflow or match");
}

} // namespace

int main() {
	testSpeedChangeEvents();
	testSuppressionPolicy();
	testMilestoneThrottling();

	if (failures != 0) {
		fprintf(stderr, "%d test(s) failed\n", failures);
		return EXIT_FAILURE;
	}

	printf("KeplerFixup policy tests passed.\n");
	return EXIT_SUCCESS;
}
