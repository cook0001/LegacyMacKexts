// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "coretrust_hooks.hpp"
#include "anchor_provider.hpp"
#include "trust_store.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLocks.h>

namespace ctanchor {

namespace {

constexpr const char *kSymGetAppleRoot = "_X509ChainGetAppleRootUsingKeyIdentifier";
constexpr const char *kSymPolicySetRoots = "_X509PolicySetFlagsForRoots";
constexpr const char *kSymAppleRootFlags = "_AppleRootFlags";
constexpr size_t kMaxPrologueScanBytes = 0x300;

IOLock *gStoreLock = nullptr;
bool gDebugEnabled = false;
bool gHooked = false;
bool gSkipNativeNullPolicy = false;

mach_vm_address_t gOrigGetAppleRoot = 0;
mach_vm_address_t gOrigPolicySetRoots = 0;

uint64_t gLookupMatches = 0;
uint64_t gPolicyMatches = 0;
uint64_t gNullPolicySkips = 0;

const CoreTrustCert *wrapGetAppleRootUsingKeyIdentifier(const OctetString *skid, int includeTestRoots) {
	const CoreTrustCert *nativeRoot = nullptr;
	if (gOrigGetAppleRoot != 0) {
		nativeRoot = FunctionCast(wrapGetAppleRootUsingKeyIdentifier, gOrigGetAppleRoot)(skid, includeTestRoots);
	}
	if (nativeRoot != nullptr)
		return nativeRoot;

	const CoreTrustCert *customRoot = globalTrustStore().findBySkid(skid);
	if (customRoot != nullptr) {
		const uint64_t matches = __atomic_add_fetch(&gLookupMatches, 1ULL, __ATOMIC_RELAXED);
		if (gDebugEnabled && (matches == 1 || (matches & (matches - 1)) == 0)) {
			SYSLOG("ctanchor", "matched custom root by SKID (total=%llu)",
			       static_cast<unsigned long long>(matches));
		}
	}
	return customRoot;
}

void wrapPolicySetFlagsForRoots(const void *policy, CoreTrustCert *cert) {
	if (policy == nullptr) {
		if (__atomic_load_n(&gSkipNativeNullPolicy, __ATOMIC_ACQUIRE)) {
			__atomic_add_fetch(&gNullPolicySkips, 1ULL, __ATOMIC_RELAXED);
			return;
		}
		if (gOrigPolicySetRoots != 0) {
			FunctionCast(wrapPolicySetFlagsForRoots, gOrigPolicySetRoots)(policy, cert);
		}
		return;
	}

	if (gOrigPolicySetRoots != 0) {
		FunctionCast(wrapPolicySetFlagsForRoots, gOrigPolicySetRoots)(policy, cert);
	}

	if (cert == nullptr || !policyAllowsAppleRoots(policy))
		return;

	TrustStore &store = globalTrustStore();
	if (store.matchesSpki(&cert->spki)) {
		cert->policyFlags |= store.appleRootFlags();
		const uint64_t matches = __atomic_add_fetch(&gPolicyMatches, 1ULL, __ATOMIC_RELAXED);
		if (gDebugEnabled && (matches == 1 || (matches & (matches - 1)) == 0)) {
			SYSLOG("ctanchor", "applied root policy flags by SPKI (total=%llu)",
			       static_cast<unsigned long long>(matches));
		}
	}
}

} // namespace

void configureHooks(bool debugEnabled) noexcept {
	gDebugEnabled = debugEnabled;
}

bool initStoreLock() noexcept {
	if (gStoreLock == nullptr) {
		gStoreLock = IOLockAlloc();
	}
	return gStoreLock != nullptr;
}

void lockStore() noexcept {
	if (gStoreLock != nullptr) {
		IOLockLock(gStoreLock);
	}
}

void unlockStore() noexcept {
	if (gStoreLock != nullptr) {
		IOLockUnlock(gStoreLock);
	}
}

bool hookCoreTrust(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
	if (__atomic_load_n(&gHooked, __ATOMIC_ACQUIRE))
		return true;

	// Resolve _AppleRootFlags dynamically from the loaded CoreTrust image so
	// every supported macOS release receives its exact native policy bitmask.
	const mach_vm_address_t flagsSym = patcher.solveSymbol(index, kSymAppleRootFlags, address, size);
	if (flagsSym != 0) {
		const uint64_t resolvedFlags = *reinterpret_cast<const uint64_t *>(flagsSym);
		if (resolvedFlags != 0) {
			lockStore();
			globalTrustStore().setAppleRootFlags(resolvedFlags);
			unlockStore();
			SYSLOG("ctanchor", "resolved _AppleRootFlags = 0x%llx",
			       static_cast<unsigned long long>(resolvedFlags));
		}
	} else {
		patcher.clearError();
		SYSLOG("ctanchor", "_AppleRootFlags symbol absent, using fallback 0x%llx",
		       static_cast<unsigned long long>(kDefaultAppleRootFlags));
	}

	const mach_vm_address_t getRootAddr = patcher.solveSymbol(index, kSymGetAppleRoot, address, size);
	if (getRootAddr == 0) {
		SYSLOG("ctanchor", "failed to resolve %s", kSymGetAppleRoot);
		patcher.clearError();
		return false;
	}

	const mach_vm_address_t policyFnAddr = patcher.solveSymbol(index, kSymPolicySetRoots, address, size);
	if (policyFnAddr == 0) {
		SYSLOG("ctanchor", "failed to resolve %s", kSymPolicySetRoots);
		patcher.clearError();
		return false;
	}

	size_t scanBytes = kMaxPrologueScanBytes;
	if (address != 0 && size != 0 && policyFnAddr >= address && policyFnAddr < address + size) {
		const size_t avail = static_cast<size_t>((address + size) - policyFnAddr);
		if (avail < scanBytes)
			scanBytes = avail;
	}
	const bool nullPrologue = hasNullPolicyEarlyReturnPrologue(
		reinterpret_cast<const uint8_t *>(policyFnAddr),
		scanBytes
	);
	__atomic_store_n(&gSkipNativeNullPolicy, nullPrologue, __ATOMIC_RELEASE);

	KernelPatcher::RouteRequest requests[] = {
		KernelPatcher::RouteRequest(kSymGetAppleRoot, wrapGetAppleRootUsingKeyIdentifier, gOrigGetAppleRoot),
		KernelPatcher::RouteRequest(kSymPolicySetRoots, wrapPolicySetFlagsForRoots, gOrigPolicySetRoots),
	};

	if (!patcher.routeMultipleLong(index, requests, address, size)) {
		SYSLOG("ctanchor", "failed to route CoreTrust hooks (err %d)", patcher.getError());
		patcher.clearError();
		return false;
	}

	__atomic_store_n(&gHooked, true, __ATOMIC_RELEASE);
	publishServiceProperties();
	SYSLOG("ctanchor", "hooked CoreTrust (skipNullPrologue=%d)", nullPrologue ? 1 : 0);
	return true;
}

HookStats getHookStats() noexcept {
	return HookStats {
		__atomic_load_n(&gHooked, __ATOMIC_ACQUIRE),
		__atomic_load_n(&gSkipNativeNullPolicy, __ATOMIC_ACQUIRE),
		globalTrustStore().appleRootFlags(),
		__atomic_load_n(&gLookupMatches, __ATOMIC_RELAXED),
		__atomic_load_n(&gPolicyMatches, __ATOMIC_RELAXED),
		__atomic_load_n(&gNullPolicySkips, __ATOMIC_RELAXED),
	};
}

} // namespace ctanchor
