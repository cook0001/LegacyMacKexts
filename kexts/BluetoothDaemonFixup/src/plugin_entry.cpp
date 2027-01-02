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
#include <stdint.h>
#include <string.h>

#include "bt_hooks.hpp"
#include "bt_policy.hpp"

namespace {

#ifndef LMK_BUILD_TAG
#define LMK_BUILD_TAG "local"
#endif

constexpr const char *kTelemetryDictKey = "org.legacymackexts.BluetoothDaemonFixup";
constexpr const char *kTelemetryStatusKey = "org.legacymackexts.bluetoothdaemonfixup.status";

struct Telemetry {
	const char *status;
	const char *stage;
	int32_t kernelMajor;
	uint32_t runMode;
	int32_t registerError;
	char hostModel[64];
	bool bridgeDetected;
	bool knownUsbBtMac;
	bool patchAdvRetry;
	bool patchUsbExit;
	bool forcePatch;
	uint32_t retryDelayMs;
	bool debugEnabled;
	bool pageRouteInstalled;
	bool rangeRouteInstalled;
	bool execListenerInstalled;
	bool usbNotifierInstalled;
	int32_t pageRouteError;
	int32_t rangeRouteError;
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

void setDictUInt64(OSDictionary *dict, const char *key, uint64_t val) {
	if (OSNumber *n = OSNumber::withNumber(val, 64)) {
		dict->setObject(key, n);
		n->release();
	}
}

void setDictBool(OSDictionary *dict, const char *key, bool val) {
	dict->setObject(key, val ? kOSBooleanTrue : kOSBooleanFalse);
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
	OSObject *prop = entry->copyProperty(key);
	if (prop != nullptr) {
		if (const OSData *data = OSDynamicCast(OSData, prop)) {
			const unsigned int len = data->getLength();
			const auto *bytes = static_cast<const char *>(data->getBytesNoCopy());
			if (bytes != nullptr && len > 0) {
				size_t copyLen = len < (outSize - 1) ? len : (outSize - 1);
				memcpy(out, bytes, copyLen);
				out[copyLen] = '\0';
				ok = (out[0] != '\0');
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

void publishTelemetry() {
	IOService *resources = IOService::getResourceService();
	if (resources == nullptr && ADDPR(selfInstance) == nullptr)
		return;

	OSDictionary *dict = OSDictionary::withCapacity(36);
	if (dict == nullptr)
		return;

	const btdfx::RuntimeStats stats = btdfx::getRuntimeStats();

	setDictString(dict, "version", xStringify(MODULE_VERSION));
	setDictString(dict, "build", LMK_BUILD_TAG);
	setDictString(dict, "status", gTelemetry.status != nullptr ? gTelemetry.status : "unknown");
	setDictString(dict, "stage", gTelemetry.stage != nullptr ? gTelemetry.stage : "none");
	setDictInt32(dict, "kernel-major", gTelemetry.kernelMajor);
	setDictInt32(dict, "run-mode", static_cast<int32_t>(gTelemetry.runMode));
	setDictInt32(dict, "register-error", gTelemetry.registerError);
	setDictString(dict, "host-model", gTelemetry.hostModel);
	setDictBool(dict, "bridge-detected", gTelemetry.bridgeDetected);
	setDictBool(dict, "known-usb-bt-mac", gTelemetry.knownUsbBtMac);
	setDictBool(dict, "patch-adv-retry", gTelemetry.patchAdvRetry);
	setDictBool(dict, "patch-usb-exit", gTelemetry.patchUsbExit);
	setDictBool(dict, "force-patch", gTelemetry.forcePatch);
	setDictUInt64(dict, "retry-delay-ms", stats.retryDelayMs);
	setDictBool(dict, "debug", gTelemetry.debugEnabled);
	setDictBool(dict, "page-route", gTelemetry.pageRouteInstalled);
	setDictBool(dict, "range-route", gTelemetry.rangeRouteInstalled);
	setDictBool(dict, "exec-listener", gTelemetry.execListenerInstalled);
	setDictBool(dict, "usb-notifier", gTelemetry.usbNotifierInstalled);
	setDictInt32(dict, "page-route-error", gTelemetry.pageRouteError);
	setDictInt32(dict, "range-route-error", gTelemetry.rangeRouteError);
	setDictInt32(dict, "usb-bt-devices", stats.usbBtDeviceCount);
	setDictBool(dict, "usb-bt-ever-detected", stats.usbBtEverDetected);
	setDictBool(dict, "plan-ready", stats.planReady);
	setDictUInt64(dict, "exec-hits", stats.execHits);
	setDictUInt64(dict, "resolve-ok", stats.resolveOk);
	setDictUInt64(dict, "resolve-fail", stats.resolveFail);
	setDictUInt64(dict, "adv-retry-patched", stats.advRetryPatched);
	setDictUInt64(dict, "usb-exit-patched", stats.usbExitPatched);
	setDictUInt64(dict, "mismatch-count", stats.mismatchCount);
	setDictUInt64(dict, "skipped-hardware", stats.skippedHardware);
	setDictUInt64(dict, "adv-retry-file-offset", stats.advRetryFileOffset);
	setDictUInt64(dict, "usb-exit-file-offset", stats.usbExitFileOffset);
	setDictString(dict, "resolve-error", stats.lastResolveError != nullptr ? stats.lastResolveError : "none");

	if (resources != nullptr) {
		resources->setProperty(kTelemetryDictKey, dict);
		if (OSString *statusStr = OSString::withCString(gTelemetry.status != nullptr ? gTelemetry.status : "unknown")) {
			resources->setProperty(kTelemetryStatusKey, statusStr);
			statusStr->release();
		}
	}

	if (ADDPR(selfInstance) != nullptr) {
		ADDPR(selfInstance)->setProperty("BluetoothDaemonFixupStatus", dict);
	}

	dict->release();
}

void onPatcherLoad(void *, KernelPatcher &patcher) {
	gTelemetry.stage = "on-patcher-load";
	gTelemetry.kernelMajor = static_cast<int32_t>(getKernelVersion());
	gTelemetry.runMode = lilu.getRunMode();

	if ((gTelemetry.runMode & LiluAPI::RunningNormal) == 0) {
		gTelemetry.status = "dormant:runmode";
		publishTelemetry();
		return;
	}
	if (getKernelVersion() < KernelVersion::Monterey) {
		gTelemetry.status = "dormant:kernel";
		publishTelemetry();
		return;
	}

	char dtModel[64] {};
	readDeviceTreeString("/", "model", dtModel, sizeof(dtModel));
	const auto &devInfo = BaseDeviceInfo::get();
	const char *hostModel = btdfx::selectHostModel(dtModel, devInfo.modelIdentifier);
	strlcpy(gTelemetry.hostModel, hostModel, sizeof(gTelemetry.hostModel));

	const bool hasBridge = hasDeviceTreeBridgeModel();
	gTelemetry.bridgeDetected = hasBridge;
	// T2 Macs use internal UART/BridgeOS Bluetooth; only activate on T2 if an external
	// USB Bluetooth controller is actually attached (usbBtDeviceCount > 0) or forced.
	gTelemetry.knownUsbBtMac = !hasBridge && btdfx::isKnownUsbBluetoothMacModel(hostModel);

	btdfx::Config cfg {
		gTelemetry.patchAdvRetry,
		gTelemetry.patchUsbExit,
		gTelemetry.retryDelayMs,
		gTelemetry.knownUsbBtMac,
		gTelemetry.forcePatch,
		gTelemetry.debugEnabled,
	};
	btdfx::configure(cfg);

	btdfx::HookDiagnostics diag {};
	const bool ok = btdfx::installHooks(patcher, &diag);
	gTelemetry.status = diag.status != nullptr ? diag.status : (ok ? "active" : "failed:hook");
	gTelemetry.pageRouteInstalled = diag.pageRouteInstalled;
	gTelemetry.rangeRouteInstalled = diag.rangeRouteInstalled;
	gTelemetry.execListenerInstalled = diag.execListenerInstalled;
	gTelemetry.usbNotifierInstalled = diag.usbNotifierInstalled;
	gTelemetry.pageRouteError = diag.pageRouteError;
	gTelemetry.rangeRouteError = diag.rangeRouteError;

	publishTelemetry();
	if (ok) {
		btdfx::setTelemetryCallback(publishTelemetry);
	}
}

void pluginStart() {
	memset(&gTelemetry, 0, sizeof(gTelemetry));
	gTelemetry.status = "pending";
	gTelemetry.stage = "plugin-start";
	gTelemetry.kernelMajor = static_cast<int32_t>(getKernelVersion());
	gTelemetry.runMode = lilu.getRunMode();
	gTelemetry.patchAdvRetry = !checkKernelArgument("-btdfx-no-adv-retry");
	gTelemetry.patchUsbExit = !checkKernelArgument("-btdfx-no-usb-exit");
	gTelemetry.forcePatch = checkKernelArgument("-btdfxforce");
	uint32_t customDelayMs = btdfx::kDefaultRetryDelayMs;
	if (PE_parse_boot_argn("btdfx_delay_ms", &customDelayMs, sizeof(customDelayMs))) {
		gTelemetry.retryDelayMs = btdfx::clampRetryDelayMs(customDelayMs);
	} else {
		gTelemetry.retryDelayMs = btdfx::kDefaultRetryDelayMs;
	}
	gTelemetry.debugEnabled = ADDPR(debugEnabled) ||
	                          checkKernelArgument("-btdfxdbg") ||
	                          checkKernelArgument("-liludbgall");

	SYSLOG("btdfx", "BluetoothDaemonFixup %s (%s) starting on Darwin %d",
	       xStringify(MODULE_VERSION), LMK_BUILD_TAG, gTelemetry.kernelMajor);

	const auto err = lilu.onPatcherLoad(onPatcherLoad, nullptr);
	gTelemetry.registerError = static_cast<int32_t>(err);
	if (err != LiluAPI::Error::NoError) {
		gTelemetry.status = "failed:register";
		SYSLOG("btdfx", "failed to register kernel patcher callback (%d)", err);
	}

	publishTelemetry();
}

const char *bootargOff[] = { "-btdfxoff" };
const char *bootargDebug[] = { "-btdfxdbg" };
const char *bootargBeta[] = { "-btdfxbeta" };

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
