// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include <Headers/kern_api.hpp>
#include <Headers/kern_devinfo.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/plugin_start.hpp>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "airplay_hooks.hpp"
#include "airplay_policy.hpp"

namespace {

#ifndef LMK_BUILD_TAG
#define LMK_BUILD_TAG "local"
#endif

constexpr const char *kTelemetryDictKey = "org.legacymackexts.AirPlayFixup";
constexpr const char *kTelemetryStatusKey = "org.legacymackexts.airplayfixup.status";

struct Telemetry {
	const char *status;
	const char *stage;
	int32_t kernelMajor;
	uint32_t runMode;
	int32_t registerError;
	char dtModel[64];
	char liluModel[64];
	char hostModel[64];
	char spoofModel[airplay::kMaxModelLength + 1];
	char customModelArg[airplay::kMaxModelLength + 1];
	bool hasCustomModelArg;
	bool customModelValid;
	bool bridgeDetected;
	bool allowT2;
	bool debugEnabled;
	bool sysctlRootMatch;
	const char *oidSource;
	bool hwNodeFound;
	bool oidFound;
	bool oidHandlerFound;
	const char *routeMode;
	int32_t routeError;
	bool hookActive;
};

Telemetry gTelemetry {};

void setDictString(OSDictionary *dict, const char *key, const char *val) {
	if (OSString *s = OSString::withCString(val != nullptr ? val : "")) {
		dict->setObject(key, s);
		s->release();
	}
}

void setDictInt32(OSDictionary *dict, const char *key, int32_t val) {
	if (OSNumber *n = OSNumber::withNumber(static_cast<uint64_t>(static_cast<uint32_t>(val)), 32)) {
		dict->setObject(key, n);
		n->release();
	}
}

void setDictBool(OSDictionary *dict, const char *key, bool val) {
	dict->setObject(key, val ? kOSBooleanTrue : kOSBooleanFalse);
}

void publishTelemetry(const Telemetry &t) {
	IOService *resources = IOService::getResourceService();
	if (resources == nullptr && ADDPR(selfInstance) == nullptr)
		return;

	OSDictionary *dict = OSDictionary::withCapacity(24);
	if (dict == nullptr)
		return;

	setDictString(dict, "version", xStringify(MODULE_VERSION));
	setDictString(dict, "build", LMK_BUILD_TAG);
	setDictString(dict, "status", t.status != nullptr ? t.status : "unknown");
	setDictString(dict, "stage", t.stage != nullptr ? t.stage : "none");
	setDictInt32(dict, "kernel-major", t.kernelMajor);
	setDictInt32(dict, "run-mode", static_cast<int32_t>(t.runMode));
	setDictInt32(dict, "register-error", t.registerError);
	setDictString(dict, "dt-model", t.dtModel);
	setDictString(dict, "lilu-model", t.liluModel);
	setDictString(dict, "host-model", t.hostModel);
	setDictString(dict, "spoof-model", t.spoofModel);
	setDictBool(dict, "bridge-detected", t.bridgeDetected);
	setDictBool(dict, "allow-t2", t.allowT2);
	setDictBool(dict, "debug", t.debugEnabled);
	setDictBool(dict, "sysctl-root-match", t.sysctlRootMatch);
	setDictString(dict, "oid-source", t.oidSource != nullptr ? t.oidSource : "none");
	setDictBool(dict, "hw-node-found", t.hwNodeFound);
	setDictBool(dict, "oid-found", t.oidFound);
	setDictBool(dict, "oid-handler-found", t.oidHandlerFound);
	setDictString(dict, "route-mode", t.routeMode != nullptr ? t.routeMode : "none");
	setDictInt32(dict, "route-error", t.routeError);
	setDictBool(dict, "hook-active", t.hookActive);

	if (resources != nullptr) {
		resources->setProperty(kTelemetryDictKey, dict);
		if (OSString *statusStr = OSString::withCString(t.status != nullptr ? t.status : "unknown")) {
			resources->setProperty(kTelemetryStatusKey, statusStr);
			statusStr->release();
		}
	}

	if (ADDPR(selfInstance) != nullptr) {
		ADDPR(selfInstance)->setProperty("AirPlayFixupStatus", dict);
	}

	dict->release();
}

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
	gTelemetry.stage = "on-patcher-load";
	gTelemetry.kernelMajor = static_cast<int32_t>(getKernelVersion());
	gTelemetry.runMode = lilu.getRunMode();

	if ((gTelemetry.runMode & LiluAPI::RunningNormal) == 0) {
		gTelemetry.status = "dormant:runmode";
		publishTelemetry(gTelemetry);
		return;
	}
	if (getKernelVersion() < KernelVersion::Monterey) {
		gTelemetry.status = "dormant:kernel";
		publishTelemetry(gTelemetry);
		return;
	}

	readDeviceTreeString("/", "model", gTelemetry.dtModel, sizeof(gTelemetry.dtModel));
	const auto &devInfo = BaseDeviceInfo::get();
	strlcpy(gTelemetry.liluModel, devInfo.modelIdentifier, sizeof(gTelemetry.liluModel));

	const char *realModel = airplay::selectHostModel(gTelemetry.dtModel, gTelemetry.liluModel);
	strlcpy(gTelemetry.hostModel, realModel, sizeof(gTelemetry.hostModel));

	const bool hasBridge = hasDeviceTreeBridgeModel();
	gTelemetry.bridgeDetected = hasBridge;

	const bool isT2Host = hasBridge || airplay::isT2ModelIdentifier(realModel);
	const char *selectedModel = nullptr;
	if (gTelemetry.hasCustomModelArg) {
		if (gTelemetry.customModelValid) {
			if (!gTelemetry.allowT2 && isT2Host) {
				SYSLOG("airplay", "T2 host detected (model='%s', bridge=%d); ignoring airplay-model without -airplay-allow-t2",
				       realModel, hasBridge ? 1 : 0);
				gTelemetry.status = "dormant:t2";
				publishTelemetry(gTelemetry);
				return;
			}
			selectedModel = gTelemetry.customModelArg;
		} else {
			SYSLOG("airplay", "ignoring invalid airplay-model boot-arg '%s'", gTelemetry.customModelArg);
		}
	}

	if (selectedModel == nullptr)
		selectedModel = airplay::resolveSpoofModel(realModel, hasBridge, gTelemetry.allowT2);

	if (selectedModel == nullptr) {
		SYSLOG("airplay", "host model '%s' (dt='%s', lilu='%s', bridge=%d) does not require AirPlay spoof; staying dormant",
		       realModel, gTelemetry.dtModel, gTelemetry.liluModel, hasBridge ? 1 : 0);
		gTelemetry.status = (!gTelemetry.allowT2 && isT2Host) ? "dormant:t2" : "dormant:not-blocklisted";
		publishTelemetry(gTelemetry);
		return;
	}

	strlcpy(gTelemetry.spoofModel, selectedModel, sizeof(gTelemetry.spoofModel));

	airplay::Config cfg { {}, gTelemetry.debugEnabled };
	strlcpy(cfg.spoofModel, selectedModel, sizeof(cfg.spoofModel));
	airplay::configure(cfg);

	SYSLOG("airplay", "activating for host '%s' (dt='%s', lilu='%s') -> AirPlay model '%s'",
	       realModel, gTelemetry.dtModel, gTelemetry.liluModel, cfg.spoofModel);

	airplay::HookDiagnostics hookDiag {};
	const bool hooked = airplay::hookHwModelSysctl(patcher, &hookDiag);
	gTelemetry.status = hookDiag.status != nullptr ? hookDiag.status : (hooked ? "active" : "failed:hook");
	gTelemetry.sysctlRootMatch = hookDiag.sysctlRootMatch;
	gTelemetry.oidSource = hookDiag.oidSource;
	gTelemetry.hwNodeFound = hookDiag.hwNodeFound;
	gTelemetry.oidFound = hookDiag.oidFound;
	gTelemetry.oidHandlerFound = hookDiag.oidHandlerFound;
	gTelemetry.routeMode = hookDiag.routeMode;
	gTelemetry.routeError = hookDiag.routeError;
	gTelemetry.hookActive = hookDiag.hookInstalled;

	publishTelemetry(gTelemetry);
}

void pluginStart() {
	memset(&gTelemetry, 0, sizeof(gTelemetry));
	gTelemetry.status = "pending";
	gTelemetry.stage = "plugin-start";
	gTelemetry.kernelMajor = static_cast<int32_t>(getKernelVersion());
	gTelemetry.runMode = lilu.getRunMode();
	gTelemetry.oidSource = "none";
	gTelemetry.routeMode = "none";

	SYSLOG("airplay", "AirPlayFixup %s (%s) starting on Darwin %d",
	       xStringify(MODULE_VERSION), LMK_BUILD_TAG, gTelemetry.kernelMajor);

	gTelemetry.debugEnabled = ADDPR(debugEnabled) ||
	                          checkKernelArgument("-airplaydbg") ||
	                          checkKernelArgument("-liludbgall");
	gTelemetry.allowT2 = checkKernelArgument("-airplay-allow-t2");

	if (PE_parse_boot_argn("airplay-model", gTelemetry.customModelArg,
	                       static_cast<int>(sizeof(gTelemetry.customModelArg)))) {
		gTelemetry.customModelArg[sizeof(gTelemetry.customModelArg) - 1] = '\0';
		gTelemetry.hasCustomModelArg = true;
		gTelemetry.customModelValid = airplay::isValidSpoofModel(gTelemetry.customModelArg);
	}

	const auto err = lilu.onPatcherLoad(onPatcherLoad, nullptr);
	gTelemetry.registerError = static_cast<int32_t>(err);
	if (err != LiluAPI::Error::NoError) {
		gTelemetry.status = "failed:register";
		SYSLOG("airplay", "failed to register kernel patcher callback (%d)", err);
	}

	publishTelemetry(gTelemetry);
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
