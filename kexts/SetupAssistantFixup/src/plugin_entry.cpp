// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <Headers/plugin_start.hpp>
#include <IOKit/IOService.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <stdint.h>
#include <string.h>

#include "setup_hooks.hpp"

namespace {

#ifndef LMK_BUILD_TAG
#define LMK_BUILD_TAG "local"
#endif

constexpr const char *kTelemetryDictKey = "org.legacymackexts.SetupAssistantFixup";
constexpr const char *kTelemetryStatusKey = "org.legacymackexts.setupassistantfixup.status";

struct Telemetry {
	const char *status;
	const char *stage;
	int32_t kernelMajor;
	uint32_t runMode;
	int32_t registerError;
	bool patchWelcome;
	bool patchHello;
	bool forcePatch;
	bool debugEnabled;
	bool pageRouteInstalled;
	bool rangeRouteInstalled;
	bool execListenerInstalled;
	bool accelNotifierInstalled;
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

void publishTelemetry() {
	IOService *resources = IOService::getResourceService();
	if (resources == nullptr && ADDPR(selfInstance) == nullptr)
		return;

	OSDictionary *dict = OSDictionary::withCapacity(28);
	if (dict == nullptr)
		return;

	const setupfixup::RuntimeStats stats = setupfixup::getRuntimeStats();

	setDictString(dict, "version", xStringify(MODULE_VERSION));
	setDictString(dict, "build", LMK_BUILD_TAG);
	setDictString(dict, "status", gTelemetry.status != nullptr ? gTelemetry.status : "unknown");
	setDictString(dict, "stage", gTelemetry.stage != nullptr ? gTelemetry.stage : "none");
	setDictInt32(dict, "kernel-major", gTelemetry.kernelMajor);
	setDictInt32(dict, "run-mode", static_cast<int32_t>(gTelemetry.runMode));
	setDictInt32(dict, "register-error", gTelemetry.registerError);
	setDictBool(dict, "patch-welcome", gTelemetry.patchWelcome);
	setDictBool(dict, "patch-hello", gTelemetry.patchHello);
	setDictBool(dict, "force-patch", gTelemetry.forcePatch);
	setDictBool(dict, "debug", gTelemetry.debugEnabled);
	setDictBool(dict, "page-route", gTelemetry.pageRouteInstalled);
	setDictBool(dict, "range-route", gTelemetry.rangeRouteInstalled);
	setDictBool(dict, "exec-listener", gTelemetry.execListenerInstalled);
	setDictBool(dict, "accel-notifier", gTelemetry.accelNotifierInstalled);
	setDictInt32(dict, "page-route-error", gTelemetry.pageRouteError);
	setDictInt32(dict, "range-route-error", gTelemetry.rangeRouteError);
	setDictInt32(dict, "metal-accelerators", stats.metalAccelCount);
	setDictBool(dict, "plan-ready", stats.planReady);
	setDictUInt64(dict, "exec-hits", stats.execHits);
	setDictUInt64(dict, "resolve-ok", stats.resolveOk);
	setDictUInt64(dict, "resolve-fail", stats.resolveFail);
	setDictUInt64(dict, "welcome-patched", stats.welcomePatched);
	setDictUInt64(dict, "hello-patched", stats.helloPatched);
	setDictUInt64(dict, "mismatch-count", stats.mismatchCount);
	setDictUInt64(dict, "skipped-metal", stats.skippedMetal);
	setDictUInt64(dict, "welcome-file-offset", stats.welcomeFileOffset);
	setDictUInt64(dict, "hello-file-offset", stats.helloFileOffset);
	setDictString(dict, "resolve-error", stats.lastResolveError != nullptr ? stats.lastResolveError : "none");

	if (resources != nullptr) {
		resources->setProperty(kTelemetryDictKey, dict);
		if (OSString *statusStr = OSString::withCString(gTelemetry.status != nullptr ? gTelemetry.status : "unknown")) {
			resources->setProperty(kTelemetryStatusKey, statusStr);
			statusStr->release();
		}
	}

	if (ADDPR(selfInstance) != nullptr) {
		ADDPR(selfInstance)->setProperty("SetupAssistantFixupStatus", dict);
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
	if (getKernelVersion() < KernelVersion::Tahoe) {
		gTelemetry.status = "dormant:kernel";
		publishTelemetry();
		return;
	}

	setupfixup::Config cfg {
		gTelemetry.patchWelcome,
		gTelemetry.patchHello,
		gTelemetry.forcePatch,
		gTelemetry.debugEnabled,
	};
	setupfixup::configure(cfg);

	setupfixup::HookDiagnostics diag {};
	const bool ok = setupfixup::installHooks(patcher, &diag);
	gTelemetry.status = diag.status != nullptr ? diag.status : (ok ? "active" : "failed:hook");
	gTelemetry.pageRouteInstalled = diag.pageRouteInstalled;
	gTelemetry.rangeRouteInstalled = diag.rangeRouteInstalled;
	gTelemetry.execListenerInstalled = diag.execListenerInstalled;
	gTelemetry.accelNotifierInstalled = diag.accelNotifierInstalled;
	gTelemetry.pageRouteError = diag.pageRouteError;
	gTelemetry.rangeRouteError = diag.rangeRouteError;

	publishTelemetry();
	if (ok) {
		setupfixup::setTelemetryCallback(publishTelemetry);
	}
}

void pluginStart() {
	memset(&gTelemetry, 0, sizeof(gTelemetry));
	gTelemetry.status = "pending";
	gTelemetry.stage = "plugin-start";
	gTelemetry.kernelMajor = static_cast<int32_t>(getKernelVersion());
	gTelemetry.runMode = lilu.getRunMode();
	gTelemetry.patchWelcome = true;
	gTelemetry.patchHello = !checkKernelArgument("-saf-keep-hello");
	gTelemetry.forcePatch = checkKernelArgument("-safforce");
	gTelemetry.debugEnabled = ADDPR(debugEnabled) ||
	                          checkKernelArgument("-safdbg") ||
	                          checkKernelArgument("-liludbgall");

	SYSLOG("saf", "SetupAssistantFixup %s (%s) starting on Darwin %d",
	       xStringify(MODULE_VERSION), LMK_BUILD_TAG, gTelemetry.kernelMajor);

	const auto err = lilu.onPatcherLoad(onPatcherLoad, nullptr);
	gTelemetry.registerError = static_cast<int32_t>(err);
	if (err != LiluAPI::Error::NoError) {
		gTelemetry.status = "failed:register";
		SYSLOG("saf", "failed to register kernel patcher callback (%d)", err);
	}

	publishTelemetry();
}

const char *bootargOff[] = { "-safoff" };
const char *bootargDebug[] = { "-safdbg" };
const char *bootargBeta[] = { "-safbeta" };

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
	KernelVersion::Tahoe,
	KernelVersion::Tahoe,
	pluginStart
};
