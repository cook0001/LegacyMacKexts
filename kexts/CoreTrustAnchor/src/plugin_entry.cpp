// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/plugin_start.hpp>

#include "coretrust_hooks.hpp"

namespace {

const char *kextCoreTrustPath =
	"/System/Library/Extensions/CoreTrust.kext/Contents/MacOS/CoreTrust";

KernelPatcher::KextInfo kextList[] = {
	{
		"com.apple.kext.CoreTrust",
		&kextCoreTrustPath,
		1,
		{true, false, false, false, false, false},
		{},
		KernelPatcher::KextInfo::Unloaded
	},
};

void onKextLoad(void *, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (index == KernelPatcher::KextInfo::Unloaded || index != kextList[0].loadIndex)
		return;

	ctanchor::hookCoreTrust(patcher, index, address, size);
	kextList[0].switchOff();
}

#ifndef LMK_BUILD_TAG
#define LMK_BUILD_TAG "local"
#endif

void pluginStart() {
	SYSLOG("ctanchor", "CoreTrustAnchor %s (%s) starting on Darwin %d",
	       xStringify(MODULE_VERSION), LMK_BUILD_TAG, static_cast<int>(getKernelVersion()));

	if (!ctanchor::initStoreLock()) {
		SYSLOG("ctanchor", "failed to allocate trust store lock");
		kextList[0].switchOff();
		return;
	}

	const bool debugEnabled = checkKernelArgument("-ctanchordbg") || checkKernelArgument("-liludbgall");
	ctanchor::configureHooks(debugEnabled);

	const auto err = lilu.onKextLoad(kextList, arrsize(kextList), onKextLoad, nullptr);
	if (err != LiluAPI::Error::NoError) {
		SYSLOG("ctanchor", "failed to register CoreTrust kext callback (%d)", err);
	}
}

const char *bootargOff[] = { "-ctanchoroff" };
const char *bootargDebug[] = { "-ctanchordbg" };
const char *bootargBeta[] = { "-ctanchorbeta" };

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
	KernelVersion::BigSur,
	KernelVersion::Tahoe,
	pluginStart
};
