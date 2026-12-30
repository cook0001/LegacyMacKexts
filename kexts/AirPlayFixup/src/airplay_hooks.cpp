// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "airplay_hooks.hpp"

#include <Headers/kern_util.hpp>
#include <stdint.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/sysctl.h>

namespace airplay {

namespace {

using SysctlHandlerFn = int (*)(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req);

// BSD MIB numbers for CTL_HW (6) and HW_MODEL (2), gated out under -DKERNEL in MacKernelSDK.
constexpr int kCtlHwOidNumber = 6;
constexpr int kHwModelOidNumber = 2;

Config activeConfig { {}, false };
sysctl_oid *hwModelOid = nullptr;
SysctlHandlerFn orgHwModelHandler = nullptr;
bool hookInstalled = false;
uint64_t spoofedQueryCount = 0;

sysctl_oid *scanOidListByName(sysctl_oid_list *list, const char *name) {
	if (list == nullptr || name == nullptr)
		return nullptr;

	for (sysctl_oid *oid = SLIST_FIRST(list); oid != nullptr; oid = SLIST_NEXT(oid, oid_link)) {
		if (oid->oid_number == INT32_MIN)
			continue;
		if (oid->oid_name != nullptr && strcmp(oid->oid_name, name) == 0)
			return oid;
	}
	return nullptr;
}

sysctl_oid *scanOidListByNumber(sysctl_oid_list *list, int number) {
	if (list == nullptr || number <= 0)
		return nullptr;

	for (sysctl_oid *oid = SLIST_FIRST(list); oid != nullptr; oid = SLIST_NEXT(oid, oid_link)) {
		if (oid->oid_number == INT32_MIN)
			continue;
		if (oid->oid_number == number)
			return oid;
	}
	return nullptr;
}

sysctl_oid *findChildOid(sysctl_oid_list *list, const char *name, int fallbackNumber) {
	if (list == nullptr)
		return nullptr;

	if (sysctl_oid *match = scanOidListByName(list, name))
		return match;

	// XNU chains dynamically registered OIDs under sentinel nodes (oid_number == INT32_MIN).
	for (sysctl_oid *oid = SLIST_FIRST(list); oid != nullptr; oid = SLIST_NEXT(oid, oid_link)) {
		if (oid->oid_number == INT32_MIN && oid->oid_arg1 != nullptr) {
			if (sysctl_oid *match = scanOidListByName(static_cast<sysctl_oid_list *>(oid->oid_arg1), name))
				return match;
		}
	}

	if (fallbackNumber > 0) {
		if (sysctl_oid *match = scanOidListByNumber(list, fallbackNumber))
			return match;

		for (sysctl_oid *oid = SLIST_FIRST(list); oid != nullptr; oid = SLIST_NEXT(oid, oid_link)) {
			if (oid->oid_number == INT32_MIN && oid->oid_arg1 != nullptr) {
				if (sysctl_oid *match = scanOidListByNumber(static_cast<sysctl_oid_list *>(oid->oid_arg1), fallbackNumber))
					return match;
			}
		}
	}
	return nullptr;
}

sysctl_oid *lookupHwModelInRoot(sysctl_oid_list *root, bool &hwNodeFound) {
	hwNodeFound = false;
	if (root == nullptr)
		return nullptr;

	sysctl_oid *parent = findChildOid(root, "hw", kCtlHwOidNumber);
	if (parent == nullptr || (parent->oid_kind & CTLTYPE) != CTLTYPE_NODE || parent->oid_arg1 == nullptr)
		return nullptr;

	hwNodeFound = true;
	return findChildOid(static_cast<sysctl_oid_list *>(parent->oid_arg1), "model", kHwModelOidNumber);
}

bool getCallerProcessName(sysctl_req *req, char *buf, size_t size) {
	if (req == nullptr || req->p == nullptr || buf == nullptr || size == 0)
		return false;

	buf[0] = '\0';
	// proc_selfname() reads XNU's 32-byte p->p_name so extension names such as
	// AirDropHandoffExtension (23 chars) and AirDropHandoffIntentsExtension (30 chars)
	// are not truncated to 16-char p_comm, with zero vnode locking inside sysctl.
	const int pid = proc_pid(req->p);
	if (pid == proc_selfpid()) {
		proc_selfname(buf, static_cast<int>(size));
	} else {
		proc_name(pid, buf, static_cast<int>(size));
	}
	buf[size - 1] = '\0';
	return buf[0] != '\0';
}

__attribute__((noinline))
int handleHwModelQuery(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req,
                       SysctlHandlerFn fallback) {
	char procName[64] {};
	if (getCallerProcessName(req, procName, sizeof(procName)) &&
	    isAirPlayReceiverProcess(procName)) {
		const char *reply = activeConfig.spoofModel;
		const uint64_t count = __atomic_add_fetch(&spoofedQueryCount, 1ULL, __ATOMIC_RELAXED);
		if (activeConfig.debugEnabled && shouldLogMilestone(count)) {
			SYSLOG("airplay", "hw.model #%llu (%s) -> %s",
			       static_cast<unsigned long long>(count), procName, reply);
		}
		return SYSCTL_OUT(req, reply, strlen(reply) + 1);
	}

	return fallback != nullptr ? fallback(oidp, arg1, arg2, req) : EINVAL;
}

int wrapHwModelSysctl(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req) {
	SysctlHandlerFn fallback = __atomic_load_n(&orgHwModelHandler, __ATOMIC_ACQUIRE);
	sysctl_oid *targetOid = __atomic_load_n(&hwModelOid, __ATOMIC_ACQUIRE);
	if (UNLIKELY(targetOid != nullptr &&
	             oidp == targetOid &&
	             req != nullptr &&
	             req->p != nullptr &&
	             req->newptr == 0 &&
	             activeConfig.spoofModel[0] != '\0')) {
		return handleHwModelQuery(oidp, arg1, arg2, req, fallback);
	}

	return fallback != nullptr ? fallback(oidp, arg1, arg2, req) : EINVAL;
}

} // namespace

void configure(const Config &cfg) noexcept {
	activeConfig = cfg;
	activeConfig.spoofModel[kMaxModelLength] = '\0';
}

bool hookHwModelSysctl(KernelPatcher &patcher, HookDiagnostics *outDiag) {
	HookDiagnostics diag {
		"failed:unconfigured",
		"none",
		"none",
		false,
		false,
		false,
		false,
		0,
		hookInstalled,
	};

	auto finish = [&](bool ok) {
		if (outDiag != nullptr)
			*outDiag = diag;
		return ok;
	};

	if (hookInstalled) {
		diag.status = "active";
		diag.hwNodeFound = true;
		diag.oidFound = true;
		diag.oidHandlerFound = true;
		diag.hookInstalled = true;
		return finish(true);
	}
	if (activeConfig.spoofModel[0] == '\0')
		return finish(false);

	// Prefer the linker-resolved com.apple.kpi.bsd export &sysctl__children,
	// avoiding KernelPatcher symbol-table/KC segment lookup drift. Also check
	// solveSymbol() for telemetry and fallback.
	sysctl_oid_list *kpiRoot = &sysctl__children;
	patcher.clearError();
	auto *solvedRoot = reinterpret_cast<sysctl_oid_list *>(
		patcher.solveSymbol(KernelPatcher::KernelID, "_sysctl__children"));
	patcher.clearError();

	diag.sysctlRootMatch = (solvedRoot != nullptr && solvedRoot == kpiRoot);

	bool hwNodeFound = false;
	sysctl_oid *oid = lookupHwModelInRoot(kpiRoot, hwNodeFound);
	if (oid != nullptr) {
		diag.oidSource = "kpi";
		diag.hwNodeFound = true;
	} else {
		diag.hwNodeFound = hwNodeFound;
		if (solvedRoot != nullptr && solvedRoot != kpiRoot) {
			bool solvedHwFound = false;
			oid = lookupHwModelInRoot(solvedRoot, solvedHwFound);
			if (oid != nullptr) {
				diag.oidSource = "solved";
				diag.hwNodeFound = true;
			} else if (solvedHwFound) {
				diag.hwNodeFound = true;
			}
		}
	}

	if (oid == nullptr) {
		diag.status = diag.hwNodeFound ? "failed:hw-model-oid" : "failed:hw-node";
		SYSLOG("airplay", "hw.model sysctl OID unavailable (%s, rootMatch=%d); staying dormant",
		       diag.status, diag.sysctlRootMatch ? 1 : 0);
		return finish(false);
	}
	diag.oidFound = true;

	if (oid->oid_handler == nullptr) {
		diag.status = "failed:oid-handler";
		SYSLOG("airplay", "hw.model sysctl OID has null handler; staying dormant");
		return finish(false);
	}
	diag.oidHandlerFound = true;

	const auto targetHandler = reinterpret_cast<mach_vm_address_t>(oid->oid_handler);
	const auto replacement = reinterpret_cast<mach_vm_address_t>(wrapHwModelSysctl);

	// Prefer a 14-byte long route so another Lilu plugin can safely chain onto
	// sysctl_hw_generic without hitting Lilu's short-jump multiroute panic;
	// only fall back to auto routing if routeFunctionLong left the target untouched.
	patcher.clearError();
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
	mach_vm_address_t orig = patcher.routeFunctionLong(targetHandler, replacement, true, true, true);
#pragma clang diagnostic pop
	auto err = patcher.getError();
	if (orig != 0 && err == KernelPatcher::Error::NoError) {
		diag.routeMode = "long";
	} else if (orig == 0) {
		patcher.clearError();
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
		orig = patcher.routeFunction(targetHandler, replacement, true, true, true);
#pragma clang diagnostic pop
		err = patcher.getError();
		if (orig != 0 && err == KernelPatcher::Error::NoError) {
			diag.routeMode = "auto";
		}
	}

	if (orig == 0 || err != KernelPatcher::Error::NoError) {
		// If a trampoline was still installed despite a trailing error, preserve the
		// original handler pointer so non-AirPlay sysctl_hw_generic queries keep working.
		if (orig != 0)
			__atomic_store_n(&orgHwModelHandler, reinterpret_cast<SysctlHandlerFn>(orig), __ATOMIC_RELEASE);
		diag.status = "failed:route";
		diag.routeError = static_cast<int32_t>(err);
		SYSLOG("airplay", "failed to route hw.model sysctl handler (%d)", err);
		patcher.clearError();
		return finish(false);
	}

	__atomic_store_n(&orgHwModelHandler, reinterpret_cast<SysctlHandlerFn>(orig), __ATOMIC_RELEASE);
	__atomic_store_n(&hwModelOid, oid, __ATOMIC_RELEASE);
	hookInstalled = true;

	diag.status = "active";
	diag.routeError = 0;
	diag.hookInstalled = true;
	SYSLOG("airplay", "hooked hw.model sysctl for AirPlay Receiver (spoof=%s, src=%s, route=%s)",
	       activeConfig.spoofModel, diag.oidSource, diag.routeMode);
	return finish(true);
}

} // namespace airplay
