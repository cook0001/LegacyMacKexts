// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "airplay_policy.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

int failures = 0;

void check(bool cond, const char *expr, int line) {
	if (!cond) {
		std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
		++failures;
	}
}

#define EXPECT_TRUE(x) check(static_cast<bool>(x), #x, __LINE__)
#define EXPECT_FALSE(x) check(!static_cast<bool>(x), "!(" #x ")", __LINE__)
#define EXPECT_STREQ(a, b) check((a) != nullptr && std::strcmp((a), (b)) == 0, #a " == " #b, __LINE__)

void testT1Models() {
	EXPECT_STREQ(airplay::resolveSpoofModel("MacBookPro13,2", false, false), "MacBookPro16,2");
	EXPECT_STREQ(airplay::resolveSpoofModel("MacBookPro13,3", false, false), "MacBookPro16,1");
	EXPECT_STREQ(airplay::resolveSpoofModel("MacBookPro14,2", false, false), "MacBookPro16,2");
	EXPECT_STREQ(airplay::resolveSpoofModel("MacBookPro14,3", false, false), "MacBookPro16,1");
}

void testNonT1BlocklistedModels() {
	EXPECT_STREQ(airplay::resolveSpoofModel("MacBookPro13,1", false, false), "MacBookPro16,2");
	EXPECT_STREQ(airplay::resolveSpoofModel("MacBookPro14,1", false, false), "MacBookPro16,2");
	EXPECT_STREQ(airplay::resolveSpoofModel("iMac17,1", false, false), "iMac20,1");
	EXPECT_STREQ(airplay::resolveSpoofModel("iMac18,1", false, false), "iMac20,1");
	EXPECT_STREQ(airplay::resolveSpoofModel("iMac18,2", false, false), "iMac20,1");
	EXPECT_STREQ(airplay::resolveSpoofModel("iMac18,3", false, false), "iMac20,1");

	// Pre-2016 Intel models
	EXPECT_STREQ(airplay::resolveSpoofModel("MacBook8,1", false, false), "MacBookPro16,2");
	EXPECT_STREQ(airplay::resolveSpoofModel("MacBookAir7,2", false, false), "MacBookPro16,2");
	EXPECT_STREQ(airplay::resolveSpoofModel("MacBookPro9,1", false, false), "MacBookPro16,1");
	EXPECT_STREQ(airplay::resolveSpoofModel("MacBookPro11,3", false, false), "MacBookPro16,1");
	EXPECT_STREQ(airplay::resolveSpoofModel("MacBookPro12,1", false, false), "MacBookPro16,2");
	EXPECT_STREQ(airplay::resolveSpoofModel("Macmini7,1", false, false), "iMac20,1");
	EXPECT_STREQ(airplay::resolveSpoofModel("MacPro6,1", false, false), "MacPro7,1");
	EXPECT_STREQ(airplay::resolveSpoofModel("iMac14,2", false, false), "iMac20,1");
}

void testT2DefenseInDepth() {
	// Default: all T2 Macs stay dormant, including Macmini8,1 and spoofed model strings with bridge-model
	EXPECT_TRUE(airplay::resolveSpoofModel("Macmini8,1", true, false) == nullptr);
	EXPECT_TRUE(airplay::resolveSpoofModel("Macmini8,1", false, false) == nullptr);
	EXPECT_TRUE(airplay::resolveSpoofModel("MacBookPro14,3", true, false) == nullptr);
	EXPECT_TRUE(airplay::resolveSpoofModel("MacBookPro15,1", true, false) == nullptr);
	EXPECT_TRUE(airplay::resolveSpoofModel("MacBookPro16,1", true, false) == nullptr);
	EXPECT_TRUE(airplay::resolveSpoofModel("iMac20,1", true, false) == nullptr);

	// Explicit -airplay-allow-t2 enables Macmini8,1 only, still leaves native T2 models dormant
	EXPECT_STREQ(airplay::resolveSpoofModel("Macmini8,1", true, true), "iMac20,1");
	EXPECT_TRUE(airplay::resolveSpoofModel("MacBookPro15,1", true, true) == nullptr);
	EXPECT_TRUE(airplay::resolveSpoofModel("MacBookPro16,1", true, true) == nullptr);
	EXPECT_TRUE(airplay::resolveSpoofModel("iMacPro1,1", true, true) == nullptr);
}

void testUnsupportedOrAlreadySupportedModelsStayDormant() {
	EXPECT_TRUE(airplay::resolveSpoofModel(nullptr, false, false) == nullptr);
	EXPECT_TRUE(airplay::resolveSpoofModel("", false, false) == nullptr);
	EXPECT_TRUE(airplay::resolveSpoofModel("MacBookPro16,1", false, false) == nullptr);
	EXPECT_TRUE(airplay::resolveSpoofModel("MacBookPro16,2", false, false) == nullptr);
	EXPECT_TRUE(airplay::resolveSpoofModel("iMac19,1", false, false) == nullptr);
	EXPECT_TRUE(airplay::resolveSpoofModel("iMac20,1", false, false) == nullptr);
	EXPECT_TRUE(airplay::resolveSpoofModel("MacPro7,1", false, false) == nullptr);
	EXPECT_TRUE(airplay::resolveSpoofModel("MacBookPro14,30", false, false) == nullptr);
}

void testProcessAllowlist() {
	EXPECT_TRUE(airplay::isAirPlayReceiverProcess("ControlCenter"));
	EXPECT_TRUE(airplay::isAirPlayReceiverProcess("AirDropHandoffExtension"));
	EXPECT_TRUE(airplay::isAirPlayReceiverProcess("AirDropHandoffIntentsExtension"));
	EXPECT_TRUE(airplay::isAirPlayReceiverProcess("AirPlayXPCHelper"));
	EXPECT_TRUE(airplay::isAirPlayReceiverProcess("AirPlayUIAgent"));
	EXPECT_TRUE(airplay::isAirPlayReceiverProcess("System Preferences"));

	// Unrelated processes must never receive a spoofed hw.model
	EXPECT_FALSE(airplay::isAirPlayReceiverProcess(nullptr));
	EXPECT_FALSE(airplay::isAirPlayReceiverProcess(""));
	EXPECT_FALSE(airplay::isAirPlayReceiverProcess("Finder"));
	EXPECT_FALSE(airplay::isAirPlayReceiverProcess("WindowServer"));
	EXPECT_FALSE(airplay::isAirPlayReceiverProcess("softwareupdated"));
	EXPECT_FALSE(airplay::isAirPlayReceiverProcess("biometrickitd"));
	EXPECT_FALSE(airplay::isAirPlayReceiverProcess("eoshostd"));
	EXPECT_FALSE(airplay::isAirPlayReceiverProcess("ControlCenterHelper"));
	EXPECT_FALSE(airplay::isAirPlayReceiverProcess("ControlCenter "));
	EXPECT_FALSE(airplay::isAirPlayReceiverProcess("AirDropHandoff"));
}

void testModelValidation() {
	EXPECT_TRUE(airplay::isValidSpoofModel("MacBookPro16,1"));
	EXPECT_TRUE(airplay::isValidSpoofModel("MacBookPro16,2"));
	EXPECT_TRUE(airplay::isValidSpoofModel("iMac20,1"));
	EXPECT_TRUE(airplay::isValidSpoofModel("MacPro7,1"));

	EXPECT_FALSE(airplay::isValidSpoofModel(nullptr));
	EXPECT_FALSE(airplay::isValidSpoofModel(""));
	EXPECT_FALSE(airplay::isValidSpoofModel("MacBookPro16"));
	EXPECT_FALSE(airplay::isValidSpoofModel("MacBookPro16,"));
	EXPECT_FALSE(airplay::isValidSpoofModel("MacBookPro,1"));
	EXPECT_FALSE(airplay::isValidSpoofModel("16,1"));
	EXPECT_FALSE(airplay::isValidSpoofModel("iProd1,1"));
	EXPECT_FALSE(airplay::isValidSpoofModel("MacBookPro16,1,2"));
	EXPECT_FALSE(airplay::isValidSpoofModel("MacBookPro16,1a"));
	EXPECT_FALSE(airplay::isValidSpoofModel("MacBookPro 16,1"));
	EXPECT_FALSE(airplay::isValidSpoofModel("MacBookPro16,1\n"));
	EXPECT_FALSE(airplay::isValidSpoofModel("VeryLongMacModelNameExceeding31Chars1,1"));
}

void testHostModelSelection() {
	EXPECT_STREQ(airplay::selectHostModel("MacBookPro14,3", "MacBookPro14,3"), "MacBookPro14,3");
	EXPECT_STREQ(airplay::selectHostModel("MacBookPro14,3", ""), "MacBookPro14,3");
	EXPECT_STREQ(airplay::selectHostModel("MacBookPro14,3", nullptr), "MacBookPro14,3");
	EXPECT_STREQ(airplay::selectHostModel("MacBookPro14,3", "CorruptedModel"), "MacBookPro14,3");
	EXPECT_STREQ(airplay::selectHostModel("", "MacBookPro14,3"), "MacBookPro14,3");
	EXPECT_STREQ(airplay::selectHostModel(nullptr, "MacBookPro14,3"), "MacBookPro14,3");
	EXPECT_STREQ(airplay::selectHostModel(nullptr, nullptr), "");
	EXPECT_STREQ(airplay::selectHostModel("", ""), "");
}

void testMilestoneLogging() {
	EXPECT_FALSE(airplay::shouldLogMilestone(0));
	for (uint64_t i = 1; i <= 10; ++i)
		EXPECT_TRUE(airplay::shouldLogMilestone(i));
	EXPECT_FALSE(airplay::shouldLogMilestone(11));
	EXPECT_TRUE(airplay::shouldLogMilestone(20));
	EXPECT_TRUE(airplay::shouldLogMilestone(50));
	EXPECT_TRUE(airplay::shouldLogMilestone(100));
	EXPECT_FALSE(airplay::shouldLogMilestone(101));
	EXPECT_TRUE(airplay::shouldLogMilestone(500));
	EXPECT_TRUE(airplay::shouldLogMilestone(1000));
}

} // namespace

int main() {
	testT1Models();
	testNonT1BlocklistedModels();
	testT2DefenseInDepth();
	testUnsupportedOrAlreadySupportedModelsStayDormant();
	testProcessAllowlist();
	testModelValidation();
	testHostModelSelection();
	testMilestoneLogging();

	if (failures != 0) {
		std::fprintf(stderr, "AirPlayFixup policy tests: %d failure(s)\n", failures);
		return EXIT_FAILURE;
	}
	std::printf("AirPlayFixup policy tests: all passed\n");
	return EXIT_SUCCESS;
}
