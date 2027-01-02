// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "bt_hooks.hpp"

#include <Headers/kern_file.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <mach/vm_types.h>
#include <stdint.h>
#include <string.h>
#include <sys/kauth.h>
#include <sys/param.h>
#include <sys/vnode.h>

#include "bt_policy.hpp"

namespace btdfx {

namespace {

constexpr size_t kScanScratchSize = 65536;
constexpr size_t kMaxTrackedUsbDevices = 32;

Config activeConfig { true, true, kDefaultRetryDelayMs, false, false, false };
TelemetryCallback telemetryCallback = nullptr;
thread_call_t telemetryCall = nullptr;

IOLock *usbLock = nullptr;
IOService *trackedUsbBtDevices[kMaxTrackedUsbDevices] {};
size_t trackedUsbBtCount = 0;
int32_t gUsbBtDeviceCount = 0;
bool gUsbBtEverDetected = false;
IONotifier *usbPublishNotifier = nullptr;
IONotifier *usbTerminateNotifier = nullptr;

IOLock *resolveLock = nullptr;
alignas(16) uint8_t gScanScratch[kScanScratchSize] {};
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
uint64_t gAdvRetryPatched = 0;
uint64_t gUsbExitPatched = 0;
uint64_t gMismatchCount = 0;
uint64_t gSkippedHardware = 0;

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

bool readNumericProperty(IOService *service, const char *key, uint32_t &outVal) {
	if (service == nullptr || key == nullptr)
		return false;
	OSObject *prop = service->copyProperty(key);
	if (prop == nullptr)
		return false;
	bool ok = false;
	if (const OSNumber *num = OSDynamicCast(OSNumber, prop)) {
		outVal = num->unsigned32BitValue();
		ok = true;
	}
	prop->release();
	return ok;
}

bool serviceIsBluetoothUsbController(IOService *service, uint16_t &outVid, uint16_t &outPid) {
	uint32_t vid = 0;
	uint32_t pid = 0;
	uint32_t cls = 0;
	uint32_t sub = 0;
	uint32_t proto = 0;
	if (!readNumericProperty(service, "idVendor", vid) ||
	    !readNumericProperty(service, "idProduct", pid) ||
	    !readNumericProperty(service, "bDeviceClass", cls) ||
	    !readNumericProperty(service, "bDeviceSubClass", sub) ||
	    !readNumericProperty(service, "bDeviceProtocol", proto)) {
		return false;
	}
	if (vid > 0xFFFFU || pid > 0xFFFFU || cls > 0xFFU || sub > 0xFFU || proto > 0xFFU)
		return false;
	if (!isBluetoothUsbDevice(static_cast<uint16_t>(vid), static_cast<uint16_t>(pid),
	                          static_cast<uint8_t>(cls), static_cast<uint8_t>(sub),
	                          static_cast<uint8_t>(proto))) {
		return false;
	}
	outVid = static_cast<uint16_t>(vid);
	outPid = static_cast<uint16_t>(pid);
	return true;
}

void notifyTelemetry() {
	TelemetryCallback cb = __atomic_load_n(&telemetryCallback, __ATOMIC_ACQUIRE);
	if (cb != nullptr)
		cb();
}

void onTelemetryThreadCall(thread_call_param_t, thread_call_param_t) {
	notifyTelemetry();
}

void scheduleTelemetryAsync() {
	thread_call_t call = __atomic_load_n(&telemetryCall, __ATOMIC_ACQUIRE);
	if (call != nullptr) {
		thread_call_enter(call);
	}
}

bool onUsbDevicePublished(void *, void *, IOService *service, IONotifier *) {
	if (service == nullptr || usbLock == nullptr)
		return true;

	uint16_t vid = 0;
	uint16_t pid = 0;
	if (!serviceIsBluetoothUsbController(service, vid, pid))
		return true;

	bool changed = false;
	int32_t newCount = 0;

	IOLockLock(usbLock);
	bool alreadyTracked = false;
	for (size_t i = 0; i < trackedUsbBtCount; ++i) {
		if (trackedUsbBtDevices[i] == service) {
			alreadyTracked = true;
			break;
		}
	}
	if (!alreadyTracked && trackedUsbBtCount < kMaxTrackedUsbDevices) {
		trackedUsbBtDevices[trackedUsbBtCount++] = service;
		newCount = static_cast<int32_t>(trackedUsbBtCount);
		__atomic_store_n(&gUsbBtDeviceCount, newCount, __ATOMIC_RELEASE);
		__atomic_store_n(&gUsbBtEverDetected, true, __ATOMIC_RELEASE);
		changed = true;
	}
	IOLockUnlock(usbLock);

	if (changed) {
		if (activeConfig.debugEnabled) {
			SYSLOG("btdfx", "detected USB Bluetooth controller %04x:%04x (count=%d)",
			       vid, pid, newCount);
		}
		notifyTelemetry();
	}
	return true;
}

bool onUsbDeviceTerminated(void *, void *, IOService *service, IONotifier *) {
	if (service == nullptr || usbLock == nullptr)
		return true;

	bool changed = false;
	int32_t newCount = 0;

	IOLockLock(usbLock);
	for (size_t i = 0; i < trackedUsbBtCount; ++i) {
		if (trackedUsbBtDevices[i] == service) {
			trackedUsbBtDevices[i] = trackedUsbBtDevices[trackedUsbBtCount - 1];
			trackedUsbBtDevices[trackedUsbBtCount - 1] = nullptr;
			--trackedUsbBtCount;
			newCount = static_cast<int32_t>(trackedUsbBtCount);
			__atomic_store_n(&gUsbBtDeviceCount, newCount, __ATOMIC_RELEASE);
			changed = true;
			break;
		}
	}
	IOLockUnlock(usbLock);

	if (changed) {
		if (activeConfig.debugEnabled) {
			SYSLOG("btdfx", "USB Bluetooth controller terminated (count=%d)", newCount);
		}
		notifyTelemetry();
	}
	return true;
}

void removeUsbBluetoothTracker() {
	if (usbPublishNotifier != nullptr) {
		usbPublishNotifier->remove();
		usbPublishNotifier = nullptr;
	}
	if (usbTerminateNotifier != nullptr) {
		usbTerminateNotifier->remove();
		usbTerminateNotifier = nullptr;
	}
}

bool installUsbBluetoothTracker() {
	if (usbLock == nullptr) {
		usbLock = IOLockAlloc();
		if (usbLock == nullptr)
			return false;
	}

	OSDictionary *matching = IOService::serviceMatching("IOUSBHostDevice");
	if (matching == nullptr)
		return false;

	usbPublishNotifier = IOService::addMatchingNotification(
		gIOPublishNotification,
		matching,
		onUsbDevicePublished,
		nullptr,
		nullptr,
		0
	);
	usbTerminateNotifier = IOService::addMatchingNotification(
		gIOTerminatedNotification,
		matching,
		onUsbDeviceTerminated,
		nullptr,
		nullptr,
		0
	);
	matching->release();

	if (usbPublishNotifier == nullptr || usbTerminateNotifier == nullptr) {
		removeUsbBluetoothTracker();
		return false;
	}
	return true;
}

__attribute__((noinline))
void handleBluetoothdExec(vnode_t vp) {
	__atomic_add_fetch(&gExecHits, 1ULL, __ATOMIC_RELAXED);

	const int32_t usbCount = __atomic_load_n(&gUsbBtDeviceCount, __ATOMIC_ACQUIRE);
	const bool usbEver = __atomic_load_n(&gUsbBtEverDetected, __ATOMIC_ACQUIRE);
	if (!shouldPatchForHardware(activeConfig.knownUsbBtMac, usbCount, usbEver, activeConfig.forcePatch)) {
		__atomic_add_fetch(&gSkippedHardware, 1ULL, __ATOMIC_RELAXED);
		if (activeConfig.debugEnabled) {
			SYSLOG("btdfx", "bluetoothd exec without USB Bluetooth hardware (known=%d, usb=%d); skipping",
			       activeConfig.knownUsbBtMac ? 1 : 0, usbCount);
		}
		notifyTelemetry();
		return;
	}

	if (__atomic_load_n(&gPlanReady, __ATOMIC_ACQUIRE)) {
		notifyTelemetry();
		return;
	}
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
				ResolveOptions opts {
					activeConfig.patchAdvRetry,
					activeConfig.patchUsbExit,
					activeConfig.retryDelayMs,
				};
				resolved = resolveBluetoothdPlan(reader, gScanScratch, sizeof(gScanScratch), candidate, opts);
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
		SYSLOG("btdfx",
		       "resolved bluetoothd targets (known=%d, usb=%d, adv_retry=%#llx delay=%ums, usb_exit=%#llx)",
		       activeConfig.knownUsbBtMac ? 1 : 0,
		       usbCount,
		       static_cast<unsigned long long>(candidate.advRetry.valid ? candidate.advRetry.fileOffset : 0ULL),
		       candidate.retryDelayMs,
		       static_cast<unsigned long long>(candidate.usbExit.valid ? candidate.usbExit.fileOffset : 0ULL));
	} else {
		__atomic_store_n(&gLastResolveError, errLabel, __ATOMIC_RELEASE);
		__atomic_add_fetch(&gResolveFail, 1ULL, __ATOMIC_RELAXED);
		SYSLOG("btdfx", "failed to resolve bluetoothd targets (%s)", errLabel);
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
		if (UNLIKELY(path[0] == '/' && isBluetoothdPath(path))) {
			handleBluetoothdExec(reinterpret_cast<vnode_t>(arg0));
		}
	}
	return 0;
}

// Keep MAXPATHLEN isolated in a cold helper so pager hooks stay well below -Wframe-larger-than.
__attribute__((noinline))
bool matchBluetoothdVnode(vnode_t vp) {
	if (vp == nullptr)
		return false;

	if (const char *vname = vnode_getname(vp)) {
		const bool baseMatch = isBluetoothdBasename(vname);
		vnode_putname(vname);
		if (!baseMatch)
			return false;
	}

	char pathbuf[MAXPATHLEN];
	int pathlen = static_cast<int>(sizeof(pathbuf));
	if (vn_getpath(vp, pathbuf, &pathlen) != 0)
		return false;
	pathbuf[sizeof(pathbuf) - 1] = '\0';
	return isBluetoothdPath(pathbuf);
}

__attribute__((noinline))
void maybePatchBluetoothdRange(vnode_t vp, uint64_t offset, const void *data, size_t size) {
	if (!matchBluetoothdVnode(vp))
		return;

	auto *writable = const_cast<uint8_t *>(static_cast<const uint8_t *>(data));
	const ApplyResult res = applyPatchesToRange(
		offset, writable, size, activePlan,
		activeConfig.patchAdvRetry, activeConfig.patchUsbExit
	);

	if (res.appliedAdvRetry) {
		__atomic_add_fetch(&gAdvRetryPatched, 1ULL, __ATOMIC_RELAXED);
		SYSLOG("btdfx", "patched bluetoothd LeBroadcaster retry (%ums) at %#llx (range %#llx+%#zx)",
		       activePlan.retryDelayMs,
		       static_cast<unsigned long long>(activePlan.advRetry.fileOffset),
		       static_cast<unsigned long long>(offset), size);
	}
	if (res.appliedUsbExit) {
		__atomic_add_fetch(&gUsbExitPatched, 1ULL, __ATOMIC_RELAXED);
		SYSLOG("btdfx", "patched bluetoothd BTDeviceDestroy exit(0) at %#llx (range %#llx+%#zx)",
		       static_cast<unsigned long long>(activePlan.usbExit.fileOffset),
		       static_cast<unsigned long long>(offset), size);
	}
	if (res.expectedMismatch) {
		__atomic_add_fetch(&gMismatchCount, 1ULL, __ATOMIC_RELAXED);
		SYSLOG("btdfx", "skipped bluetoothd patch due to expected-bytes mismatch at range %#llx+%#zx",
		       static_cast<unsigned long long>(offset), size);
	}
	if (res.appliedAdvRetry || res.appliedUsbExit || res.expectedMismatch) {
		scheduleTelemetryAsync();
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
	if (LIKELY(!shouldPatchForHardware(activeConfig.knownUsbBtMac,
	                                   __atomic_load_n(&gUsbBtDeviceCount, __ATOMIC_ACQUIRE),
	                                   __atomic_load_n(&gUsbBtEverDetected, __ATOMIC_ACQUIRE),
	                                   activeConfig.forcePatch))) {
		return;
	}
	if (vp == nullptr || data == nullptr || validated_p == nullptr || *validated_p == 0)
		return;

	const uint64_t fileOff = static_cast<uint64_t>(offset);
	if (UNLIKELY(rangeOverlapsPlan(fileOff, PAGE_SIZE, activePlan,
	                               activeConfig.patchAdvRetry, activeConfig.patchUsbExit))) {
		maybePatchBluetoothdRange(vp, fileOff, data, PAGE_SIZE);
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
	if (LIKELY(!shouldPatchForHardware(activeConfig.knownUsbBtMac,
	                                   __atomic_load_n(&gUsbBtDeviceCount, __ATOMIC_ACQUIRE),
	                                   __atomic_load_n(&gUsbBtEverDetected, __ATOMIC_ACQUIRE),
	                                   activeConfig.forcePatch))) {
		return valid;
	}
	if (vp == nullptr || data == nullptr || size == 0)
		return valid;

	const uint64_t fileOff = static_cast<uint64_t>(offset);
	const size_t rangeSize = static_cast<size_t>(size);
	if (UNLIKELY(rangeOverlapsPlan(fileOff, rangeSize, activePlan,
	                               activeConfig.patchAdvRetry, activeConfig.patchUsbExit))) {
		maybePatchBluetoothdRange(vp, fileOff, data, rangeSize);
	}

	return valid;
}

} // namespace

void configure(const Config &cfg) noexcept {
	activeConfig = cfg;
	activeConfig.retryDelayMs = clampRetryDelayMs(
		cfg.retryDelayMs == 0 ? kDefaultRetryDelayMs : cfg.retryDelayMs
	);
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
		__atomic_load_n(&gUsbBtDeviceCount, __ATOMIC_ACQUIRE),
	};

	auto finish = [&](bool ok) {
		diag.usbBtDeviceCount = __atomic_load_n(&gUsbBtDeviceCount, __ATOMIC_ACQUIRE);
		if (outDiag != nullptr)
			*outDiag = diag;
		return ok;
	};

	if (hooksInstalled) {
		diag.status = "active";
		diag.pageRouteInstalled = (orgCsValidatePage != 0);
		diag.rangeRouteInstalled = (orgCsValidateRange != 0);
		diag.execListenerInstalled = (execListenerHandle != nullptr);
		diag.usbNotifierInstalled = (usbPublishNotifier != nullptr);
		return finish(true);
	}

	if (!activeConfig.patchAdvRetry && !activeConfig.patchUsbExit) {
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

	if (__atomic_load_n(&telemetryCall, __ATOMIC_ACQUIRE) == nullptr) {
		thread_call_t call = thread_call_allocate_with_options(
			onTelemetryThreadCall, nullptr,
			THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE
		);
		if (call != nullptr) {
			__atomic_store_n(&telemetryCall, call, __ATOMIC_RELEASE);
		}
	}

	diag.usbNotifierInstalled = installUsbBluetoothTracker();
	if (!diag.usbNotifierInstalled) {
		SYSLOG("btdfx", "failed to install IOUSBHostDevice Bluetooth notifier; refusing to activate");
		diag.status = "failed:usb-notifier";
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
		SYSLOG("btdfx", "failed to route _cs_validate_page (err %d)", diag.pageRouteError);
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
		SYSLOG("btdfx", "failed to route _cs_validate_range (err %d)", diag.rangeRouteError);
		patcher.clearError();
	}

	if (!diag.pageRouteInstalled && !diag.rangeRouteInstalled) {
		removeUsbBluetoothTracker();
		diag.usbNotifierInstalled = false;
		diag.status = "failed:cs-route";
		return finish(false);
	}

	execListenerHandle = kauth_listen_scope(KAUTH_SCOPE_FILEOP, execListener, &execCookie);
	if (execListenerHandle == nullptr) {
		SYSLOG("btdfx", "failed to register KAUTH_SCOPE_FILEOP listener");
		removeUsbBluetoothTracker();
		diag.usbNotifierInstalled = false;
		diag.status = "failed:exec-listener";
		return finish(false);
	}
	diag.execListenerInstalled = true;

	hooksInstalled = true;
	diag.status = "active";
	SYSLOG("btdfx",
	       "installed hooks (page=%d, range=%d, known_usb_mac=%d, usb_bt=%d, adv_retry=%d, delay=%ums, usb_exit=%d, force=%d)",
	       diag.pageRouteInstalled ? 1 : 0,
	       diag.rangeRouteInstalled ? 1 : 0,
	       activeConfig.knownUsbBtMac ? 1 : 0,
	       __atomic_load_n(&gUsbBtDeviceCount, __ATOMIC_ACQUIRE),
	       activeConfig.patchAdvRetry ? 1 : 0,
	       activeConfig.retryDelayMs,
	       activeConfig.patchUsbExit ? 1 : 0,
	       activeConfig.forcePatch ? 1 : 0);
	return finish(true);
}

RuntimeStats getRuntimeStats() noexcept {
	RuntimeStats stats {};
	stats.usbBtDeviceCount = __atomic_load_n(&gUsbBtDeviceCount, __ATOMIC_ACQUIRE);
	stats.usbBtEverDetected = __atomic_load_n(&gUsbBtEverDetected, __ATOMIC_ACQUIRE);
	stats.planReady = __atomic_load_n(&gPlanReady, __ATOMIC_ACQUIRE);
	stats.execHits = __atomic_load_n(&gExecHits, __ATOMIC_RELAXED);
	stats.resolveOk = __atomic_load_n(&gResolveOk, __ATOMIC_RELAXED);
	stats.resolveFail = __atomic_load_n(&gResolveFail, __ATOMIC_RELAXED);
	stats.advRetryPatched = __atomic_load_n(&gAdvRetryPatched, __ATOMIC_RELAXED);
	stats.usbExitPatched = __atomic_load_n(&gUsbExitPatched, __ATOMIC_RELAXED);
	stats.mismatchCount = __atomic_load_n(&gMismatchCount, __ATOMIC_RELAXED);
	stats.skippedHardware = __atomic_load_n(&gSkippedHardware, __ATOMIC_RELAXED);
	stats.retryDelayMs = activeConfig.retryDelayMs;
	stats.lastResolveError = __atomic_load_n(&gLastResolveError, __ATOMIC_ACQUIRE);
	if (stats.planReady) {
		stats.advRetryFileOffset = activePlan.advRetry.valid ? activePlan.advRetry.fileOffset : 0ULL;
		stats.usbExitFileOffset = activePlan.usbExit.valid ? activePlan.usbExit.fileOffset : 0ULL;
	}
	return stats;
}

} // namespace btdfx
