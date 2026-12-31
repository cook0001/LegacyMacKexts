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
#include <string.h>

#include "angle_hooks.hpp"
#include "angle_policy.h"

namespace {

#ifndef AMF_BUILD_TAG
#define AMF_BUILD_TAG "local"
#endif

bool readDeviceTreeString(const char *path, const char *key, char *out, size_t outSize) {
	if (out == nullptr || outSize == 0)
		return false;
	out[0] = '\0';
	if (gIODTPlane == nullptr)
		return false;

	IORegistryEntry *entry = IORegistryEntry::fromPath(path, gIODTPlane);
	if (entry == nullptr)
		return false;

	bool ok = false;
	if (OSObject *prop = entry->copyProperty(key)) {
		if (const OSData *data = OSDynamicCast(OSData, prop)) {
			const unsigned int rawLen = data->getLength();
			const auto *bytes = static_cast<const char *>(data->getBytesNoCopy());
			if (bytes != nullptr && rawLen > 0) {
				size_t copyLen = strnlen(bytes, rawLen);
				if (copyLen >= outSize)
					copyLen = outSize - 1;
				if (copyLen > 0) {
					memcpy(out, bytes, copyLen);
					out[copyLen] = '\0';
					ok = true;
				}
			}
		} else if (const OSString *str = OSDynamicCast(OSString, prop)) {
			const char *cstr = str->getCStringNoCopy();
			if (cstr != nullptr && cstr[0] != '\0') {
				strlcpy(out, cstr, outSize);
				ok = true;
			}
		}
		prop->release();
	}

	entry->release();
	return ok;
}

bool entryHasNonEmptyProperty(const char *path, const char *key) {
	if (gIODTPlane == nullptr)
		return false;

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

	char dtModel[64] {};
	char dtBoard[64] {};
	readDeviceTreeString("/", "model", dtModel, sizeof(dtModel));
	readDeviceTreeString("/", "board-id", dtBoard, sizeof(dtBoard));

	const auto &devInfo = BaseDeviceInfo::get();
	const char *model = angle_select_dt_or_lilu_string(dtModel, devInfo.modelIdentifier);
	const char *board = angle_select_dt_or_lilu_string(dtBoard, devInfo.boardIdentifier);
	const bool hasBridge = hasDeviceTreeBridgeModel();

	if (!angle_should_activate_kernel_hook(model, board, hasBridge)) {
		SYSLOG("angle", "platform ineligible (model='%s', dt='%s', lilu='%s', board='%s', bridge=%d); staying dormant",
		       model, dtModel, devInfo.modelIdentifier, board, hasBridge ? 1 : 0);
		return;
	}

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
