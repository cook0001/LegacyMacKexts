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

Config activeConfig { {}, false };
sysctl_oid *hwModelOid = nullptr;
SysctlHandlerFn orgHwModelHandler = nullptr;
bool hookInstalled = false;
uint64_t spoofedQueryCount = 0;

sysctl_oid *scanOidList(sysctl_oid_list *list, const char *name) {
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

sysctl_oid *findChildOid(sysctl_oid_list *list, const char *name) {
	if (list == nullptr || name == nullptr)
		return nullptr;

	if (sysctl_oid *match = scanOidList(list, name))
		return match;

	// XNU chains dynamically registered OIDs under sentinel nodes (oid_number == INT32_MIN).
	for (sysctl_oid *oid = SLIST_FIRST(list); oid != nullptr; oid = SLIST_NEXT(oid, oid_link)) {
		if (oid->oid_number == INT32_MIN && oid->oid_arg1 != nullptr) {
			if (sysctl_oid *match = scanOidList(static_cast<sysctl_oid_list *>(oid->oid_arg1), name))
				return match;
		}
	}
	return nullptr;
}

sysctl_oid *findSysctlOid(KernelPatcher &patcher, const char *parentName, const char *childName) {
	auto *root = reinterpret_cast<sysctl_oid_list *>(
		patcher.solveSymbol(KernelPatcher::KernelID, "_sysctl__children"));
	if (root == nullptr) {
		patcher.clearError();
		return nullptr;
	}

	sysctl_oid *parent = findChildOid(root, parentName);
	if (parent == nullptr || (parent->oid_kind & CTLTYPE) != CTLTYPE_NODE)
		return nullptr;

	return findChildOid(static_cast<sysctl_oid_list *>(parent->oid_arg1), childName);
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
		if (activeConfig.debugEnabled) {
			const uint64_t count = __atomic_add_fetch(&spoofedQueryCount, 1ULL, __ATOMIC_RELAXED);
			if (shouldLogMilestone(count)) {
				SYSLOG("airplay", "hw.model #%llu (%s) -> %s",
				       static_cast<unsigned long long>(count), procName, reply);
			}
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

bool hookHwModelSysctl(KernelPatcher &patcher) {
	if (hookInstalled)
		return true;
	if (activeConfig.spoofModel[0] == '\0')
		return false;

	sysctl_oid *oid = findSysctlOid(patcher, "hw", "model");
	if (oid == nullptr || oid->oid_handler == nullptr) {
		SYSLOG("airplay", "hw.model sysctl OID unavailable; staying dormant");
		return false;
	}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
	const mach_vm_address_t orig = patcher.routeFunction(
		reinterpret_cast<mach_vm_address_t>(oid->oid_handler),
		reinterpret_cast<mach_vm_address_t>(wrapHwModelSysctl),
		true, true, true);
#pragma clang diagnostic pop

	if (orig == 0 || patcher.getError() != KernelPatcher::Error::NoError) {
		SYSLOG("airplay", "failed to route hw.model sysctl handler (%d)", patcher.getError());
		patcher.clearError();
		return false;
	}

	__atomic_store_n(&orgHwModelHandler, reinterpret_cast<SysctlHandlerFn>(orig), __ATOMIC_RELEASE);
	__atomic_store_n(&hwModelOid, oid, __ATOMIC_RELEASE);
	hookInstalled = true;
	SYSLOG("airplay", "hooked hw.model sysctl for AirPlay Receiver (spoof=%s)", activeConfig.spoofModel);
	return true;
}

} // namespace airplay
