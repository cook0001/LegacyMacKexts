// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "kepler_hooks.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOReturn.h>
#include <libkern/c++/OSMetaClass.h>

namespace kepler {

namespace {

constexpr const char *kDisplayChangeSymbols[] = {
	"__ZN18IOAccelDisplayPipe22display_change_handlerEPvP13IOFramebufferiS0_",
	"__ZN19IOAccelDisplayPipe222display_change_handlerEPvP13IOFramebufferiS0_",
};

Config activeConfig { true, false };
mach_vm_address_t orgDisplayChangeHandler = 0;
bool speedHookInstalled = false;
uint64_t suppressedEventCount = 0;

// Non-static member method ABI: (this, ref, IOFramebuffer*, event, info).
// On Kepler, nvAccelerator::systemWillChangeSpeed / systemDidChangeSpeed are empty
// no-ops, while IONDRVFramebuffer::ndrvUpdatePowerState still performs cscSetPowerState
// between events 9 and 10 regardless of IOAccelDisplayPipe's notification callback.
IOReturn wrapDisplayChangeHandler(void *that, void *ref, OSMetaClassBase *fb, int event, void *info) {
	if (activeConfig.speedFixEnabled && isSpeedChangeEvent(event)) {
		const bool isNvda = (fb != nullptr && fb->metaCast(kNvdaClassName) != nullptr);
		if (shouldSuppressDisplayChange(event, isNvda, activeConfig)) {
			if (activeConfig.debugEnabled) {
				const uint64_t count = __atomic_add_fetch(&suppressedEventCount, 1ULL, __ATOMIC_RELAXED);
				if (shouldLogMilestone(count)) {
					SYSLOG("kepler", "suppressed %llu NVDA speed-change events (last event=%d)",
					       static_cast<unsigned long long>(count), event);
				}
			}
			return kIOReturnSuccess;
		}
	}

	if (orgDisplayChangeHandler == 0)
		return kIOReturnError;

	return FunctionCast(wrapDisplayChangeHandler, orgDisplayChangeHandler)(that, ref, fb, event, info);
}

} // namespace

void configure(const Config &cfg) noexcept {
	activeConfig = cfg;
}

bool hookIOAcceleratorFamily2(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (!activeConfig.speedFixEnabled || speedHookInstalled)
		return speedHookInstalled;

	const char *matchedSymbol = nullptr;
	for (size_t i = 0; i < arrsize(kDisplayChangeSymbols); ++i) {
		if (patcher.solveSymbol(index, kDisplayChangeSymbols[i], address, size) != 0) {
			matchedSymbol = kDisplayChangeSymbols[i];
			break;
		}
		patcher.clearError();
	}

	if (matchedSymbol == nullptr) {
		SYSLOG("kepler", "display_change_handler symbol not found in IOAcceleratorFamily2");
		return false;
	}

	KernelPatcher::RouteRequest request(matchedSymbol, wrapDisplayChangeHandler, orgDisplayChangeHandler);
	if (!patcher.routeMultiple(index, &request, 1, address, size)) {
		SYSLOG("kepler", "failed to route %s (err %d)", matchedSymbol, patcher.getError());
		patcher.clearError();
		return false;
	}

	speedHookInstalled = true;
	SYSLOG("kepler", "hooked %s", matchedSymbol);
	return true;
}

} // namespace kepler
