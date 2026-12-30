// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include <Headers/kern_api.hpp>
#include <Headers/kern_devinfo.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/plugin_start.hpp>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IORegistryEntry.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <string.h>

#include "airplay_hooks.hpp"
#include "airplay_policy.hpp"

namespace {

#ifndef LMK_BUILD_TAG
#define LMK_BUILD_TAG "local"
#endif

bool entryHasNonEmptyProperty(const char *path, const char *key) {
	IORegistryEntry *entry = IORegistryEntry::fromPath(path, gIODTPlane);
	if (entry == nullptr)
		return false;

	bool present = false;
	OSObject *prop = entry->copyProperty(key);
	if (prop != nullptr) {
		if (const OSData *data = OSDynamicCast(OSData, prop)) {
			const unsigned int len = data->getLength();
			const auto *bytes = static_cast<const uint8_t *>(data->getBytesNoCopy());
			if (bytes != nullptr) {
				for (unsigned int i = 0; i < len; ++i) {
					if (bytes[i] != 0) {
						present = true;
						break;
					}
				}
			}
		} else if (const OSString *str = OSDynamicCast(OSString, prop)) {
			if (str->getLength() > 0)
				present = true;
		}
		prop->release();
	}
	entry->release();
	return present;
}

bool hasDeviceTreeBridgeModel() {
	return entryHasNonEmptyProperty("/chosen", "bridge-model") ||
	       entryHasNonEmptyProperty("/efi/platform", "bridge-model");
}

void onPatcherLoad(void *, KernelPatcher &patcher) {
	if ((lilu.getRunMode() & LiluAPI::RunningNormal) == 0)
		return;
	if (getKernelVersion() < KernelVersion::Monterey)
		return;
	airplay::hookHwModelSysctl(patcher);
}

void pluginStart() {
	SYSLOG("airplay", "AirPlayFixup %s (%s) starting on Darwin %d",
	       xStringify(MODULE_VERSION), LMK_BUILD_TAG, static_cast<int>(getKernelVersion()));

	const bool debugEnabled = checkKernelArgument("-airplaydbg") || checkKernelArgument("-liludbgall");
	const bool allowT2 = checkKernelArgument("-airplay-allow-t2");
	const bool hasBridge = hasDeviceTreeBridgeModel();
	const auto &devInfo = BaseDeviceInfo::get();
	const char *realModel = devInfo.modelIdentifier;

	const char *selectedModel = nullptr;
	char customModel[airplay::kMaxModelLength + 1] {};
	if (PE_parse_boot_argn("airplay-model", customModel, static_cast<int>(sizeof(customModel)))) {
		customModel[sizeof(customModel) - 1] = '\0';
		if (airplay::isValidSpoofModel(customModel)) {
			if (!allowT2 && (hasBridge || airplay::isT2ModelIdentifier(realModel))) {
				SYSLOG("airplay", "T2 host detected (model='%s', bridge=%d); ignoring airplay-model without -airplay-allow-t2",
				       realModel, hasBridge ? 1 : 0);
				return;
			}
			selectedModel = customModel;
		} else {
			SYSLOG("airplay", "ignoring invalid airplay-model boot-arg '%s'", customModel);
		}
	}

	if (selectedModel == nullptr)
		selectedModel = airplay::resolveSpoofModel(realModel, hasBridge, allowT2);

	if (selectedModel == nullptr) {
		SYSLOG("airplay", "host model '%s' (bridge=%d) does not require AirPlay spoof; staying dormant",
		       realModel, hasBridge ? 1 : 0);
		return;
	}

	airplay::Config cfg { {}, debugEnabled };
	strlcpy(cfg.spoofModel, selectedModel, sizeof(cfg.spoofModel));
	airplay::configure(cfg);

	SYSLOG("airplay", "activating for host '%s' -> AirPlay model '%s'", realModel, cfg.spoofModel);

	const auto err = lilu.onPatcherLoad(onPatcherLoad, nullptr);
	if (err != LiluAPI::Error::NoError) {
		SYSLOG("airplay", "failed to register kernel patcher callback (%d)", err);
	}
}

const char *bootargOff[] = { "-airplayoff" };
const char *bootargDebug[] = { "-airplaydbg" };
const char *bootargBeta[] = { "-airplaybeta" };

} // namespace

PluginConfiguration ADDPR(config) {
	xStringify(PRODUCT_NAME),
	parseModuleVersion(xStringify(MODULE_VERSION)),
	LiluAPI::AllowNormal,
	bootargOff,
	arrsize(bootargOff),
	bootargDebug,
	arrsize(bootargDebug),
	bootargBeta,
	arrsize(bootargBeta),
	KernelVersion::Monterey,
	KernelVersion::Tahoe,
	pluginStart
};
