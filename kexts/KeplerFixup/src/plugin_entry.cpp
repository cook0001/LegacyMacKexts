// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/plugin_start.hpp>

#include "kepler_hooks.hpp"
#include "kepler_policy.hpp"

namespace {

const char *kextIOAccel2Path =
	"/System/Library/Extensions/IOAcceleratorFamily2.kext/Contents/MacOS/IOAcceleratorFamily2";

KernelPatcher::KextInfo kextList[] = {
	{
		"com.apple.iokit.IOAcceleratorFamily2",
		&kextIOAccel2Path,
		1,
		{true, false, false, false, false, false},
		{},
		KernelPatcher::KextInfo::Unloaded
	},
};

void onKextLoad(void *, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (index == KernelPatcher::KextInfo::Unloaded || index != kextList[0].loadIndex)
		return;

	kepler::hookIOAcceleratorFamily2(patcher, index, address, size);
	kextList[0].switchOff();
}

#ifndef LMK_BUILD_TAG
#define LMK_BUILD_TAG "local"
#endif

void pluginStart() {
	SYSLOG("kepler", "KeplerFixup %s (%s) starting on Darwin %d",
	       xStringify(MODULE_VERSION), LMK_BUILD_TAG, static_cast<int>(getKernelVersion()));

	kepler::Config cfg {
		!checkKernelArgument("-kepler-nospeedfix"),
		checkKernelArgument("-keplerdbg") || checkKernelArgument("-liludbgall"),
	};
	kepler::configure(cfg);

	if (!cfg.speedFixEnabled) {
		SYSLOG("kepler", "speed-change suppression disabled via -kepler-nospeedfix");
		kextList[0].switchOff();
		return;
	}

	auto err = lilu.onKextLoad(kextList, arrsize(kextList), onKextLoad, nullptr);
	if (err != LiluAPI::Error::NoError) {
		SYSLOG("kepler", "failed to register IOAcceleratorFamily2 hook (%d)", err);
	}
}

const char *bootargOff[] = { "-kepleroff" };
const char *bootargDebug[] = { "-keplerdbg" };
const char *bootargBeta[] = { "-keplerbeta" };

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
