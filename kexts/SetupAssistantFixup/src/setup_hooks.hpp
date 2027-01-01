// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef SETUP_ASSISTANT_FIXUP_HOOKS_HPP
#define SETUP_ASSISTANT_FIXUP_HOOKS_HPP

#include <Headers/kern_patcher.hpp>
#include <stdint.h>

namespace setupfixup {

struct Config {
	bool patchWelcome;
	bool patchHello;
	bool forcePatch;
	bool debugEnabled;
};

struct HookDiagnostics {
	const char *status;
	bool pageRouteInstalled;
	bool rangeRouteInstalled;
	bool execListenerInstalled;
	bool accelNotifierInstalled;
	int32_t pageRouteError;
	int32_t rangeRouteError;
	int32_t metalAccelCount;
};

struct RuntimeStats {
	int32_t metalAccelCount;
	bool planReady;
	uint64_t execHits;
	uint64_t resolveOk;
	uint64_t resolveFail;
	uint64_t welcomePatched;
	uint64_t helloPatched;
	uint64_t mismatchCount;
	uint64_t skippedMetal;
	uint64_t welcomeFileOffset;
	uint64_t helloFileOffset;
	const char *lastResolveError;
};

using TelemetryCallback = void (*)();

void configure(const Config &cfg) noexcept;
void setTelemetryCallback(TelemetryCallback onTelemetryUpdate) noexcept;
bool installHooks(KernelPatcher &patcher, HookDiagnostics *outDiag = nullptr);
RuntimeStats getRuntimeStats() noexcept;

} // namespace setupfixup

#endif // SETUP_ASSISTANT_FIXUP_HOOKS_HPP
