// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "angle_hooks.hpp"

#include <Headers/kern_util.hpp>
#include <libkern/c++/OSObject.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/vnode.h>

#include "angle_policy.h"

namespace angle {

namespace {

using ProcGetExecutableVnodeFn = vnode_t (*)(proc_t);

Config activeConfig { true, false };
mach_vm_address_t orgMacIokitCheckGetProperty = 0;
ProcGetExecutableVnodeFn fnProcGetExecutableVnode = nullptr;
bool hookInstalled = false;
uint64_t gatedQueryCount = 0;

// Keep the MAXPATHLEN buffer isolated in a cold helper so the fast path of
// wrapMacIokitCheckGetProperty stays lightweight and within -Wframe-larger-than.
__attribute__((noinline))
bool matchCurrentProcess(char *outName, size_t outSize) {
	proc_t p = proc_self();
	if (p == nullptr)
		return false;

	bool matched = false;
	bool resolvedExecPath = false;

	if (fnProcGetExecutableVnode != nullptr) {
		vnode_t vp = fnProcGetExecutableVnode(p);
		if (vp != nullptr) {
			char pathbuf[MAXPATHLEN];
			int pathlen = static_cast<int>(sizeof(pathbuf));
			const int err = vn_getpath(vp, pathbuf, &pathlen);
			vnode_put(vp);
			if (err == 0 && pathbuf[0] != '\0') {
				pathbuf[sizeof(pathbuf) - 1] = '\0';
				resolvedExecPath = true;
				const char *base = angle_path_basename(pathbuf);
				if (angle_is_smbios_gated_process(base)) {
					if (outName != nullptr && outSize > 0)
						strlcpy(outName, base, outSize);
					matched = true;
				}
			}
		}
	}

	if (!resolvedExecPath) {
		char procname[64] {};
		proc_name(proc_pid(p), procname, static_cast<int>(sizeof(procname)));
		procname[sizeof(procname) - 1] = '\0';
		if (angle_is_smbios_gated_process(procname)) {
			if (outName != nullptr && outSize > 0)
				strlcpy(outName, procname, outSize);
			matched = true;
		}
	}

	proc_rele(p);
	return matched;
}

int wrapMacIokitCheckGetProperty(kauth_cred_t cred, OSObject *obj, const char *name) {
	if (UNLIKELY(activeConfig.modelGateEnabled &&
	             name != nullptr &&
	             name[0] == 'm' &&
	             strcmp(name, "model") == 0 &&
	             obj != nullptr &&
	             obj->metaCast("IOPlatformExpertDevice") != nullptr)) {
		char matchedName[128] {};
		const bool wantName = activeConfig.debugEnabled;
		if (matchCurrentProcess(wantName ? matchedName : nullptr, wantName ? sizeof(matchedName) : 0)) {
			if (wantName) {
				const uint64_t count = __atomic_add_fetch(&gatedQueryCount, 1ULL, __ATOMIC_RELAXED);
				if (angle_should_log_milestone(count)) {
					SYSLOG("angle", "gated IOPlatformExpertDevice:model #%llu for %s",
					       static_cast<unsigned long long>(count), matchedName);
				}
			}
			return EPERM;
		}
	}

	if (orgMacIokitCheckGetProperty == 0)
		return 0;

	return FunctionCast(wrapMacIokitCheckGetProperty, orgMacIokitCheckGetProperty)(cred, obj, name);
}

} // namespace

void configure(const Config &cfg) noexcept {
	activeConfig = cfg;
}

bool hookMacIokitCheckGetProperty(KernelPatcher &patcher) {
	if (!activeConfig.modelGateEnabled || hookInstalled)
		return hookInstalled;

	patcher.clearError();
	const mach_vm_address_t execVnodeSym =
		patcher.solveSymbol(KernelPatcher::KernelID, "_proc_getexecutablevnode");
	if (execVnodeSym != 0) {
		fnProcGetExecutableVnode = reinterpret_cast<ProcGetExecutableVnodeFn>(execVnodeSym);
	} else {
		SYSLOG("angle", "_proc_getexecutablevnode unavailable, using proc_name fallback");
	}
	patcher.clearError();

	KernelPatcher::RouteRequest request(
		"_mac_iokit_check_get_property",
		wrapMacIokitCheckGetProperty,
		orgMacIokitCheckGetProperty
	);
	if (!patcher.routeMultipleLong(KernelPatcher::KernelID, &request, 1)) {
		SYSLOG("angle", "failed to route _mac_iokit_check_get_property (err %d)", patcher.getError());
		patcher.clearError();
		return false;
	}

	hookInstalled = true;
	SYSLOG("angle", "routed _mac_iokit_check_get_property for browser SMBIOS gating");
	return true;
}

} // namespace angle
