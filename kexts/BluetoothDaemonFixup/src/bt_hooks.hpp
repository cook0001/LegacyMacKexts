// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef BLUETOOTH_DAEMON_FIXUP_HOOKS_HPP
#define BLUETOOTH_DAEMON_FIXUP_HOOKS_HPP

#include <Headers/kern_patcher.hpp>
#include <stdint.h>

namespace btdfx {

struct Config {
	bool patchAdvRetry;
	bool patchUsbExit;
	uint32_t retryDelayMs;
	bool knownUsbBtMac;
	bool forcePatch;
	bool debugEnabled;
};

struct HookDiagnostics {
	const char *status;
	bool pageRouteInstalled;
	bool rangeRouteInstalled;
	bool execListenerInstalled;
	bool usbNotifierInstalled;
	int32_t pageRouteError;
	int32_t rangeRouteError;
	int32_t usbBtDeviceCount;
};

struct RuntimeStats {
	int32_t usbBtDeviceCount;
	bool usbBtEverDetected;
	bool planReady;
	uint64_t execHits;
	uint64_t resolveOk;
	uint64_t resolveFail;
	uint64_t advRetryPatched;
	uint64_t usbExitPatched;
	uint64_t mismatchCount;
	uint64_t skippedHardware;
	uint64_t advRetryFileOffset;
	uint64_t usbExitFileOffset;
	uint32_t retryDelayMs;
	const char *lastResolveError;
};

using TelemetryCallback = void (*)();

void configure(const Config &cfg) noexcept;
void setTelemetryCallback(TelemetryCallback onTelemetryUpdate) noexcept;
bool installHooks(KernelPatcher &patcher, HookDiagnostics *outDiag = nullptr);
RuntimeStats getRuntimeStats() noexcept;

} // namespace btdfx

#endif // BLUETOOTH_DAEMON_FIXUP_HOOKS_HPP
