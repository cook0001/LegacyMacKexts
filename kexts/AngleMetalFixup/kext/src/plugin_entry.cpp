// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/plugin_start.hpp>

#include "angle_hooks.hpp"

namespace {

#ifndef AMF_BUILD_TAG
#define AMF_BUILD_TAG "local"
#endif

void onPatcherLoad(void *, KernelPatcher &patcher) {
	if ((lilu.getRunMode() & LiluAPI::RunningNormal) == 0)
		return;
	if (getKernelVersion() < KernelVersion::Monterey)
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
