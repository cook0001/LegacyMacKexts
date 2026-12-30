// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "airplay_policy.hpp"

#include <string.h>

namespace airplay {

namespace {

struct ModelMapping {
	const char *realModel;
	const char *spoofModel;
};

// Models in AirPlaySupport.framework's APSSystemSupportsWiFiUDM blocklist,
// mapped to form-factor-matched Intel models natively supported through macOS 26.
constexpr ModelMapping kBlocklistedModels[] = {
	// T1 MacBook Pros (2016-2017)
	{ "MacBookPro13,2", "MacBookPro16,2" },
	{ "MacBookPro13,3", "MacBookPro16,1" },
	{ "MacBookPro14,2", "MacBookPro16,2" },
	{ "MacBookPro14,3", "MacBookPro16,1" },

	// Non-T1 Skylake/Kaby Lake MacBook Pros and iMacs (UDM blocklist)
	{ "MacBookPro13,1", "MacBookPro16,2" },
	{ "MacBookPro14,1", "MacBookPro16,2" },
	{ "iMac17,1",       "iMac20,1"       },
	{ "iMac18,1",       "iMac20,1"       },
	{ "iMac18,2",       "iMac20,1"       },
	{ "iMac18,3",       "iMac20,1"       },

	// T2 Mac mini 2018 (only active when allowT2 is explicitly requested)
	{ "Macmini8,1",     "iMac20,1"       },

	// Pre-2016 Intel models in AirPlaySupport's H.265/UDM blocklist
	{ "MacBook8,1",     "MacBookPro16,2" },
	{ "MacBookAir5,1",  "MacBookPro16,2" },
	{ "MacBookAir5,2",  "MacBookPro16,2" },
	{ "MacBookAir6,1",  "MacBookPro16,2" },
	{ "MacBookAir6,2",  "MacBookPro16,2" },
	{ "MacBookAir7,1",  "MacBookPro16,2" },
	{ "MacBookAir7,2",  "MacBookPro16,2" },
	{ "MacBookPro9,1",  "MacBookPro16,1" },
	{ "MacBookPro9,2",  "MacBookPro16,2" },
	{ "MacBookPro10,1", "MacBookPro16,1" },
	{ "MacBookPro10,2", "MacBookPro16,2" },
	{ "MacBookPro11,1", "MacBookPro16,2" },
	{ "MacBookPro11,2", "MacBookPro16,1" },
	{ "MacBookPro11,3", "MacBookPro16,1" },
	{ "MacBookPro11,4", "MacBookPro16,1" },
	{ "MacBookPro11,5", "MacBookPro16,1" },
	{ "MacBookPro12,1", "MacBookPro16,2" },
	{ "Macmini6,1",     "iMac20,1"       },
	{ "Macmini6,2",     "iMac20,1"       },
	{ "Macmini7,1",     "iMac20,1"       },
	{ "MacPro5,1",      "MacPro7,1"      },
	{ "MacPro6,1",      "MacPro7,1"      },
	{ "iMac13,1",       "iMac20,1"       },
	{ "iMac13,2",       "iMac20,1"       },
	{ "iMac13,3",       "iMac20,1"       },
	{ "iMac14,1",       "iMac20,1"       },
	{ "iMac14,2",       "iMac20,1"       },
	{ "iMac14,3",       "iMac20,1"       },
	{ "iMac14,4",       "iMac20,1"       },
	{ "iMac15,1",       "iMac20,1"       },
	{ "iMac16,1",       "iMac20,1"       },
	{ "iMac16,2",       "iMac20,1"       },
};

constexpr const char *kT2Models[] = {
	"iMacPro1,1",
	"Macmini8,1",
	"MacBookAir8,1",
	"MacBookAir8,2",
	"MacBookAir9,1",
	"MacBookPro15,1",
	"MacBookPro15,2",
	"MacBookPro15,3",
	"MacBookPro15,4",
	"MacBookPro16,1",
	"MacBookPro16,2",
	"MacBookPro16,3",
	"MacBookPro16,4",
	"MacPro7,1",
	"iMac20,1",
	"iMac20,2",
};

// Processes that query APSSystemSupportsWiFiUDM / CoreUtils GetDeviceModelString
// for AirPlay Receiver eligibility and settings UI. All names fit within XNU's
// 32-byte p->p_name returned by proc_selfname().
constexpr const char *kAirPlayProcesses[] = {
	"ControlCenter",
	"AirDropHandoffExtension",
	"AirDropHandoffIntentsExtension",
	"AirPlayXPCHelper",
	"AirPlayUIAgent",
	"System Preferences",
};

bool isAsciiAlpha(char c) noexcept {
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool isAsciiDigit(char c) noexcept {
	return c >= '0' && c <= '9';
}

bool containsSubstring(const char *haystack, const char *needle) noexcept {
	const size_t nlen = strlen(needle);
	if (nlen == 0)
		return true;
	for (size_t i = 0; haystack[i] != '\0'; ++i) {
		if (strncmp(haystack + i, needle, nlen) == 0)
			return true;
	}
	return false;
}

} // namespace

bool isValidSpoofModel(const char *model) noexcept {
	if (model == nullptr || model[0] == '\0')
		return false;

	// CoreUtils GetDeviceModelString rejects strings without ',' or containing "iProd".
	if (containsSubstring(model, "iProd"))
		return false;

	size_t len = 0;
	bool sawAlpha = false;
	bool sawComma = false;
	bool digitBeforeComma = false;
	bool digitAfterComma = false;

	while (model[len] != '\0') {
		if (len >= kMaxModelLength)
			return false;
		const char c = model[len];
		if (isAsciiAlpha(c)) {
			if (sawComma)
				return false;
			sawAlpha = true;
		} else if (isAsciiDigit(c)) {
			if (sawComma)
				digitAfterComma = true;
			else
				digitBeforeComma = true;
		} else if (c == ',') {
			if (sawComma || !sawAlpha || !digitBeforeComma)
				return false;
			sawComma = true;
		} else {
			return false;
		}
		++len;
	}

	return len >= 5 && sawAlpha && sawComma && digitBeforeComma && digitAfterComma;
}

bool isAirPlayReceiverProcess(const char *procName) noexcept {
	if (procName == nullptr || procName[0] == '\0')
		return false;

	for (const char *target : kAirPlayProcesses) {
		if (strcmp(procName, target) == 0)
			return true;
	}
	return false;
}

bool isT2ModelIdentifier(const char *model) noexcept {
	if (model == nullptr || model[0] == '\0')
		return false;

	for (const char *t2 : kT2Models) {
		if (strcmp(model, t2) == 0)
			return true;
	}
	return false;
}

const char *selectHostModel(const char *dtModel, const char *liluModel) noexcept {
	if (dtModel != nullptr && dtModel[0] != '\0')
		return dtModel;
	if (liluModel != nullptr && liluModel[0] != '\0')
		return liluModel;
	return "";
}

const char *resolveSpoofModel(const char *realModel, bool hasBridgeModel, bool allowT2) noexcept {
	if (realModel == nullptr || realModel[0] == '\0')
		return nullptr;

	if (!allowT2 && (hasBridgeModel || isT2ModelIdentifier(realModel)))
		return nullptr;

	for (const auto &entry : kBlocklistedModels) {
		if (strcmp(realModel, entry.realModel) == 0)
			return entry.spoofModel;
	}
	return nullptr;
}

bool shouldLogMilestone(uint64_t count) noexcept {
	if (count == 0)
		return false;
	if (count <= 10)
		return true;
	if (count == 20 || count == 50 || count == 100)
		return true;
	return (count % 500ULL) == 0;
}

} // namespace airplay
