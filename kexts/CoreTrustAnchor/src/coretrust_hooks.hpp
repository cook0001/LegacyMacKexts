// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef CORETRUST_ANCHOR_CORETRUST_HOOKS_HPP
#define CORETRUST_ANCHOR_CORETRUST_HOOKS_HPP

#include <Headers/kern_patcher.hpp>
#include <stdint.h>

namespace ctanchor {

struct HookStats {
	bool hooked;
	bool skipNativeNullPolicy;
	uint64_t appleRootFlags;
	uint64_t lookupMatches;
	uint64_t policyMatches;
	uint64_t nullPolicySkips;
};

void configureHooks(bool debugEnabled) noexcept;
void lockStore() noexcept;
void unlockStore() noexcept;
bool initStoreLock() noexcept;

bool hookCoreTrust(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);
HookStats getHookStats() noexcept;

} // namespace ctanchor

#endif // CORETRUST_ANCHOR_CORETRUST_HOOKS_HPP
