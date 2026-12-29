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

#include "angle_hooks.hpp"
#include "angle_policy.h"

namespace {

#ifndef AMF_BUILD_TAG
#define AMF_BUILD_TAG "local"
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

bool isEligibleTargetPlatform(const char **outModel, const char **outBoard, bool *outHasBridge) {
	const auto &devInfo = BaseDeviceInfo::get();
	const bool hasBridge = hasDeviceTreeBridgeModel();
	if (outModel != nullptr)
		*outModel = devInfo.modelIdentifier;
	if (outBoard != nullptr)
		*outBoard = devInfo.boardIdentifier;
	if (outHasBridge != nullptr)
		*outHasBridge = hasBridge;

	return angle_should_activate_kernel_hook(devInfo.modelIdentifier, devInfo.boardIdentifier, hasBridge);
}

void onPatcherLoad(void *, KernelPatcher &patcher) {
	if ((lilu.getRunMode() & LiluAPI::RunningNormal) == 0)
		return;
	if (getKernelVersion() < KernelVersion::Monterey)
		return;
	if (!isEligibleTargetPlatform(nullptr, nullptr, nullptr))
		return;
	angle::hookMacIokitCheckGetProperty(patcher);
}

void pluginStart() {
	SYSLOG("angle", "AngleMetalFixup %s (%s) starting on Darwin %d",
	       xStringify(MODULE_VERSION), AMF_BUILD_TAG, static_cast<int>(getKernelVersion()));

	angle::Config cfg {
		!checkKernelArgument("-angle-nomodel"),
		checkKernelArgument("-angledbg") || checkKernelArgument("-liludbgall"),
	};
	angle::configure(cfg);

	if (!cfg.modelGateEnabled) {
		SYSLOG("angle", "IOPlatformExpertDevice:model gating disabled via -angle-nomodel");
		return;
	}

	const char *model = "";
	const char *board = "";
	bool hasBridge = false;
	if (!isEligibleTargetPlatform(&model, &board, &hasBridge)) {
		SYSLOG("angle", "platform ineligible (model='%s', board='%s', bridge=%d); staying dormant",
		       model != nullptr ? model : "", board != nullptr ? board : "", hasBridge ? 1 : 0);
		return;
	}

	const auto err = lilu.onPatcherLoad(onPatcherLoad, nullptr);
	if (err != LiluAPI::Error::NoError) {
		SYSLOG("angle", "failed to register kernel patcher callback (%d)", err);
	}
}

const char *bootargOff[] = { "-angleoff" };
const char *bootargDebug[] = { "-angledbg" };
const char *bootargBeta[] = { "-anglebeta" };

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
