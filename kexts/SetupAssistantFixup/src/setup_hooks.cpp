// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "setup_hooks.hpp"

#include <Headers/kern_file.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <mach/vm_types.h>
#include <stdint.h>
#include <string.h>
#include <sys/kauth.h>
#include <sys/param.h>
#include <sys/vnode.h>

#include "setup_policy.hpp"

namespace setupfixup {

namespace {

constexpr size_t kMaxTrackedAccelerators = 32;

Config activeConfig { true, true, false, false };
TelemetryCallback telemetryCallback = nullptr;

IOLock *accelLock = nullptr;
IOService *trackedMetalAccels[kMaxTrackedAccelerators] {};
size_t trackedMetalCount = 0;
int32_t gMetalAccelCount = 0;
IONotifier *accelPublishNotifier = nullptr;
IONotifier *accelTerminateNotifier = nullptr;

IOLock *resolveLock = nullptr;
ResolvedPlan activePlan {};
bool gPlanReady = false;
const char *gLastResolveError = "pending";

kauth_listener_t execListenerHandle = nullptr;
uint8_t execCookie = 0;

mach_vm_address_t orgCsValidatePage = 0;
mach_vm_address_t orgCsValidateRange = 0;
bool hooksInstalled = false;

uint64_t gExecHits = 0;
uint64_t gResolveOk = 0;
uint64_t gResolveFail = 0;
uint64_t gWelcomePatched = 0;
uint64_t gHelloPatched = 0;
uint64_t gMismatchCount = 0;
uint64_t gSkippedMetal = 0;

struct VnodeReadCtx {
	vnode_t vp;
	vfs_context_t ctxt;
};

bool readFromVnode(void *rawCtx, uint64_t offset, void *dst, size_t size) noexcept {
	auto *ctx = static_cast<VnodeReadCtx *>(rawCtx);
	if (ctx == nullptr || ctx->vp == nullptr || ctx->ctxt == nullptr || dst == nullptr)
		return false;
	if (offset > static_cast<uint64_t>(INT64_MAX))
		return false;
	return FileIO::readFileData(dst, static_cast<off_t>(offset), size, ctx->vp, ctx->ctxt) == 0;
}

bool serviceHasMetalPlugin(IOService *service) {
	if (service == nullptr)
		return false;
	bool hasMetal = false;
	if (OSObject *prop = service->copyProperty("MetalPluginName")) {
		if (const OSString *str = OSDynamicCast(OSString, prop)) {
			hasMetal = (str->getLength() > 0);
		}
		prop->release();
	}
	return hasMetal;
}

void notifyTelemetry() {
	TelemetryCallback cb = __atomic_load_n(&telemetryCallback, __ATOMIC_ACQUIRE);
	if (cb != nullptr)
		cb();
}

bool onAcceleratorPublished(void *, void *, IOService *service, IONotifier *) {
	if (service == nullptr || accelLock == nullptr)
		return true;
	if (!serviceHasMetalPlugin(service))
		return true;

	bool changed = false;
	int32_t newCount = 0;

	IOLockLock(accelLock);
	bool alreadyTracked = false;
	for (size_t i = 0; i < trackedMetalCount; ++i) {
		if (trackedMetalAccels[i] == service) {
			alreadyTracked = true;
			break;
		}
	}
	if (!alreadyTracked && trackedMetalCount < kMaxTrackedAccelerators) {
		trackedMetalAccels[trackedMetalCount++] = service;
		newCount = static_cast<int32_t>(trackedMetalCount);
		__atomic_store_n(&gMetalAccelCount, newCount, __ATOMIC_RELEASE);
		changed = true;
	}
	IOLockUnlock(accelLock);

	if (changed) {
		if (activeConfig.debugEnabled) {
			SYSLOG("saf", "detected Metal IOAccelerator (count=%d)", newCount);
		}
		notifyTelemetry();
	}
	return true;
}

bool onAcceleratorTerminated(void *, void *, IOService *service, IONotifier *) {
	if (service == nullptr || accelLock == nullptr)
		return true;

	bool changed = false;
	int32_t newCount = 0;

	IOLockLock(accelLock);
	for (size_t i = 0; i < trackedMetalCount; ++i) {
		if (trackedMetalAccels[i] == service) {
			trackedMetalAccels[i] = trackedMetalAccels[trackedMetalCount - 1];
			trackedMetalAccels[trackedMetalCount - 1] = nullptr;
			--trackedMetalCount;
			newCount = static_cast<int32_t>(trackedMetalCount);
			__atomic_store_n(&gMetalAccelCount, newCount, __ATOMIC_RELEASE);
			changed = true;
			break;
		}
	}
	IOLockUnlock(accelLock);

	if (changed) {
		if (activeConfig.debugEnabled) {
			SYSLOG("saf", "Metal IOAccelerator terminated (count=%d)", newCount);
		}
		notifyTelemetry();
	}
	return true;
}

void removeMetalAcceleratorTracker() {
	if (accelPublishNotifier != nullptr) {
		accelPublishNotifier->remove();
		accelPublishNotifier = nullptr;
	}
	if (accelTerminateNotifier != nullptr) {
		accelTerminateNotifier->remove();
		accelTerminateNotifier = nullptr;
	}
}

bool installMetalAcceleratorTracker() {
	if (accelLock == nullptr) {
		accelLock = IOLockAlloc();
		if (accelLock == nullptr)
			return false;
	}

	OSDictionary *matching = IOService::serviceMatching("IOAccelerator");
	if (matching == nullptr)
		return false;

	accelPublishNotifier = IOService::addMatchingNotification(
		gIOPublishNotification,
		matching,
		onAcceleratorPublished,
		nullptr,
		nullptr,
		0
	);
	accelTerminateNotifier = IOService::addMatchingNotification(
		gIOTerminatedNotification,
		matching,
		onAcceleratorTerminated,
		nullptr,
		nullptr,
		0
	);
	matching->release();

	if (accelPublishNotifier == nullptr || accelTerminateNotifier == nullptr) {
		removeMetalAcceleratorTracker();
		return false;
	}
	return true;
}

__attribute__((noinline))
void handleSetupAssistantExec(vnode_t vp) {
	__atomic_add_fetch(&gExecHits, 1ULL, __ATOMIC_RELAXED);

	const int32_t metalCount = __atomic_load_n(&gMetalAccelCount, __ATOMIC_ACQUIRE);
	if (!shouldPatchNow(metalCount, activeConfig.forcePatch)) {
		__atomic_add_fetch(&gSkippedMetal, 1ULL, __ATOMIC_RELAXED);
		if (activeConfig.debugEnabled) {
			SYSLOG("saf", "Setup Assistant exec with %d Metal IOAccelerator(s); skipping patch", metalCount);
		}
		notifyTelemetry();
		return;
	}

	if (__atomic_load_n(&gPlanReady, __ATOMIC_ACQUIRE))
		return;
	if (vp == nullptr || resolveLock == nullptr)
		return;

	IOLockLock(resolveLock);
	if (__atomic_load_n(&gPlanReady, __ATOMIC_ACQUIRE)) {
		IOLockUnlock(resolveLock);
		return;
	}

	bool resolved = false;
	ResolvedPlan candidate {};
	const char *errLabel = "vnode-ref-failed";

	if (vnode_getwithref(vp) == 0) {
		vfs_context_t ctxt = vfs_context_create(nullptr);
		if (ctxt != nullptr) {
			const size_t fsize = FileIO::readFileSize(vp, ctxt);
			if (fsize >= 64) {
				VnodeReadCtx rctx { vp, ctxt };
				ReadCallbacks reader { readFromVnode, &rctx, static_cast<uint64_t>(fsize) };
				resolved = resolveSetupAssistantPlan(reader, candidate,
				                                     activeConfig.patchWelcome,
				                                     activeConfig.patchHello);
				errLabel = candidate.error != nullptr ? candidate.error : "unknown";
			} else {
				errLabel = "file-size-zero";
			}
			vfs_context_rele(ctxt);
		} else {
			errLabel = "vfs-context-failed";
		}
		vnode_put(vp);
	}

	if (resolved) {
		activePlan = candidate;
		__atomic_store_n(&gLastResolveError, "ok", __ATOMIC_RELEASE);
		__atomic_store_n(&gPlanReady, true, __ATOMIC_RELEASE);
		__atomic_add_fetch(&gResolveOk, 1ULL, __ATOMIC_RELAXED);
		SYSLOG("saf", "resolved Setup Assistant targets (metal=%d, welcome=%#llx, hello=%#llx)",
		       metalCount,
		       static_cast<unsigned long long>(candidate.skipWelcome.valid ? candidate.skipWelcome.fileOffset : 0ULL),
		       static_cast<unsigned long long>(candidate.showHello.valid ? candidate.showHello.fileOffset : 0ULL));
	} else {
		__atomic_store_n(&gLastResolveError, errLabel, __ATOMIC_RELEASE);
		__atomic_add_fetch(&gResolveFail, 1ULL, __ATOMIC_RELAXED);
		SYSLOG("saf", "failed to resolve Setup Assistant targets (%s)", errLabel);
	}

	IOLockUnlock(resolveLock);

	notifyTelemetry();
}

int execListener(kauth_cred_t, void *idata, kauth_action_t action,
                 uintptr_t arg0, uintptr_t arg1, uintptr_t, uintptr_t) {
	if (UNLIKELY(idata == &execCookie &&
	             action == KAUTH_FILEOP_EXEC &&
	             arg0 != 0 &&
	             arg1 != 0)) {
		const char *path = reinterpret_cast<const char *>(arg1);
		if (UNLIKELY(path[0] == '/' && isSetupAssistantPath(path))) {
			handleSetupAssistantExec(reinterpret_cast<vnode_t>(arg0));
		}
	}
	return 0;
}

// Keep MAXPATHLEN isolated in a cold helper so pager hooks stay well below -Wframe-larger-than.
__attribute__((noinline))
bool matchSetupAssistantVnode(vnode_t vp) {
	if (vp == nullptr)
		return false;

	if (const char *vname = vnode_getname(vp)) {
		const bool baseMatch = isSetupAssistantBasename(vname);
		vnode_putname(vname);
		if (!baseMatch)
			return false;
	}

	char pathbuf[MAXPATHLEN];
	int pathlen = static_cast<int>(sizeof(pathbuf));
	if (vn_getpath(vp, pathbuf, &pathlen) != 0)
		return false;
	pathbuf[sizeof(pathbuf) - 1] = '\0';
	return isSetupAssistantPath(pathbuf);
}

__attribute__((noinline))
void maybePatchSetupAssistantRange(vnode_t vp, uint64_t offset, const void *data, size_t size) {
	if (!matchSetupAssistantVnode(vp))
		return;

	auto *writable = const_cast<uint8_t *>(static_cast<const uint8_t *>(data));
	const ApplyResult res = applyPatchesToRange(
		offset, writable, size, activePlan,
		activeConfig.patchWelcome, activeConfig.patchHello
	);

	if (res.appliedWelcome) {
		__atomic_add_fetch(&gWelcomePatched, 1ULL, __ATOMIC_RELAXED);
		SYSLOG("saf", "patched Setup Assistant shouldSkipWelcomeToMac at %#llx (range %#llx+%#zx)",
		       static_cast<unsigned long long>(activePlan.skipWelcome.fileOffset),
		       static_cast<unsigned long long>(offset), size);
	}
	if (res.appliedHello) {
		__atomic_add_fetch(&gHelloPatched, 1ULL, __ATOMIC_RELAXED);
		SYSLOG("saf", "patched Setup Assistant shouldShowHello at %#llx (range %#llx+%#zx)",
		       static_cast<unsigned long long>(activePlan.showHello.fileOffset),
		       static_cast<unsigned long long>(offset), size);
	}
	if (res.expectedMismatch) {
		__atomic_add_fetch(&gMismatchCount, 1ULL, __ATOMIC_RELAXED);
		SYSLOG("saf", "skipped Setup Assistant patch due to expected-bytes mismatch at range %#llx+%#zx",
		       static_cast<unsigned long long>(offset), size);
	}
}

void wrapCsValidatePage(vnode_t vp, memory_object_t pager, memory_object_offset_t offset,
                        const void *data, int *validated_p, int *tainted_p, int *nx_p) {
	if (orgCsValidatePage != 0) {
		FunctionCast(wrapCsValidatePage, orgCsValidatePage)(
			vp, pager, offset, data, validated_p, tainted_p, nx_p
		);
	}

	if (LIKELY(!__atomic_load_n(&gPlanReady, __ATOMIC_ACQUIRE)))
		return;
	if (LIKELY(!shouldPatchNow(__atomic_load_n(&gMetalAccelCount, __ATOMIC_ACQUIRE), activeConfig.forcePatch)))
		return;
	if (vp == nullptr || data == nullptr || validated_p == nullptr || *validated_p == 0)
		return;

	const uint64_t fileOff = static_cast<uint64_t>(offset);
	if (UNLIKELY(rangeOverlapsPlan(fileOff, PAGE_SIZE, activePlan,
	                               activeConfig.patchWelcome, activeConfig.patchHello))) {
		maybePatchSetupAssistantRange(vp, fileOff, data, PAGE_SIZE);
	}
}

boolean_t wrapCsValidateRange(vnode_t vp, memory_object_t pager, memory_object_offset_t offset,
                              const void *data, vm_size_t size, unsigned *out_flags) {
	boolean_t valid = FALSE;
	if (orgCsValidateRange != 0) {
		valid = FunctionCast(wrapCsValidateRange, orgCsValidateRange)(
			vp, pager, offset, data, size, out_flags
		);
	}

	if (LIKELY(!valid || !__atomic_load_n(&gPlanReady, __ATOMIC_ACQUIRE)))
		return valid;
	if (LIKELY(!shouldPatchNow(__atomic_load_n(&gMetalAccelCount, __ATOMIC_ACQUIRE), activeConfig.forcePatch)))
		return valid;
	if (vp == nullptr || data == nullptr || size == 0)
		return valid;

	const uint64_t fileOff = static_cast<uint64_t>(offset);
	const size_t rangeSize = static_cast<size_t>(size);
	if (UNLIKELY(rangeOverlapsPlan(fileOff, rangeSize, activePlan,
	                               activeConfig.patchWelcome, activeConfig.patchHello))) {
		maybePatchSetupAssistantRange(vp, fileOff, data, rangeSize);
	}

	return valid;
}

} // namespace

void configure(const Config &cfg) noexcept {
	activeConfig = cfg;
}

void setTelemetryCallback(TelemetryCallback onTelemetryUpdate) noexcept {
	__atomic_store_n(&telemetryCallback, onTelemetryUpdate, __ATOMIC_RELEASE);
}

bool installHooks(KernelPatcher &patcher, HookDiagnostics *outDiag) {
	HookDiagnostics diag {
		"failed:init",
		false,
		false,
		false,
		false,
		0,
		0,
		__atomic_load_n(&gMetalAccelCount, __ATOMIC_ACQUIRE),
	};

	auto finish = [&](bool ok) {
		diag.metalAccelCount = __atomic_load_n(&gMetalAccelCount, __ATOMIC_ACQUIRE);
		if (outDiag != nullptr)
			*outDiag = diag;
		return ok;
	};

	if (hooksInstalled) {
		diag.status = "active";
		diag.pageRouteInstalled = (orgCsValidatePage != 0);
		diag.rangeRouteInstalled = (orgCsValidateRange != 0);
		diag.execListenerInstalled = (execListenerHandle != nullptr);
		diag.accelNotifierInstalled = (accelPublishNotifier != nullptr);
		return finish(true);
	}

	if (!activeConfig.patchWelcome && !activeConfig.patchHello) {
		diag.status = "dormant:no-targets";
		return finish(false);
	}

	if (resolveLock == nullptr) {
		resolveLock = IOLockAlloc();
		if (resolveLock == nullptr) {
			diag.status = "failed:lock";
			return finish(false);
		}
	}

	diag.accelNotifierInstalled = installMetalAcceleratorTracker();
	if (!diag.accelNotifierInstalled) {
		SYSLOG("saf", "failed to install IOAccelerator Metal notifier; refusing to activate");
		diag.status = "failed:accel-notifier";
		return finish(false);
	}

	patcher.clearError();
	KernelPatcher::RouteRequest pageRoute(
		"_cs_validate_page",
		wrapCsValidatePage,
		orgCsValidatePage
	);
	if (patcher.routeMultipleLong(KernelPatcher::KernelID, &pageRoute, 1)) {
		diag.pageRouteInstalled = true;
	} else {
		diag.pageRouteError = static_cast<int32_t>(patcher.getError());
		SYSLOG("saf", "failed to route _cs_validate_page (err %d)", diag.pageRouteError);
		patcher.clearError();
	}

	KernelPatcher::RouteRequest rangeRoute(
		"_cs_validate_range",
		wrapCsValidateRange,
		orgCsValidateRange
	);
	if (patcher.routeMultipleLong(KernelPatcher::KernelID, &rangeRoute, 1)) {
		diag.rangeRouteInstalled = true;
	} else {
		diag.rangeRouteError = static_cast<int32_t>(patcher.getError());
		SYSLOG("saf", "failed to route _cs_validate_range (err %d)", diag.rangeRouteError);
		patcher.clearError();
	}

	if (!diag.pageRouteInstalled && !diag.rangeRouteInstalled) {
		removeMetalAcceleratorTracker();
		diag.accelNotifierInstalled = false;
		diag.status = "failed:cs-route";
		return finish(false);
	}

	execListenerHandle = kauth_listen_scope(KAUTH_SCOPE_FILEOP, execListener, &execCookie);
	if (execListenerHandle == nullptr) {
		SYSLOG("saf", "failed to register KAUTH_SCOPE_FILEOP listener");
		removeMetalAcceleratorTracker();
		diag.accelNotifierInstalled = false;
		diag.status = "failed:exec-listener";
		return finish(false);
	}
	diag.execListenerInstalled = true;

	hooksInstalled = true;
	diag.status = "active";
	SYSLOG("saf", "installed hooks (page=%d, range=%d, metal=%d, welcome=%d, hello=%d, force=%d)",
	       diag.pageRouteInstalled ? 1 : 0,
	       diag.rangeRouteInstalled ? 1 : 0,
	       __atomic_load_n(&gMetalAccelCount, __ATOMIC_ACQUIRE),
	       activeConfig.patchWelcome ? 1 : 0,
	       activeConfig.patchHello ? 1 : 0,
	       activeConfig.forcePatch ? 1 : 0);
	return finish(true);
}

RuntimeStats getRuntimeStats() noexcept {
	RuntimeStats stats {};
	stats.metalAccelCount = __atomic_load_n(&gMetalAccelCount, __ATOMIC_ACQUIRE);
	stats.planReady = __atomic_load_n(&gPlanReady, __ATOMIC_ACQUIRE);
	stats.execHits = __atomic_load_n(&gExecHits, __ATOMIC_RELAXED);
	stats.resolveOk = __atomic_load_n(&gResolveOk, __ATOMIC_RELAXED);
	stats.resolveFail = __atomic_load_n(&gResolveFail, __ATOMIC_RELAXED);
	stats.welcomePatched = __atomic_load_n(&gWelcomePatched, __ATOMIC_RELAXED);
	stats.helloPatched = __atomic_load_n(&gHelloPatched, __ATOMIC_RELAXED);
	stats.mismatchCount = __atomic_load_n(&gMismatchCount, __ATOMIC_RELAXED);
	stats.skippedMetal = __atomic_load_n(&gSkippedMetal, __ATOMIC_RELAXED);
	stats.lastResolveError = __atomic_load_n(&gLastResolveError, __ATOMIC_ACQUIRE);
	if (stats.planReady) {
		stats.welcomeFileOffset = activePlan.skipWelcome.valid ? activePlan.skipWelcome.fileOffset : 0ULL;
		stats.helloFileOffset = activePlan.showHello.valid ? activePlan.showHello.fileOffset : 0ULL;
	}
	return stats;
}

} // namespace setupfixup
