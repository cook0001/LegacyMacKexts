// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef AIRPLAY_HOOKS_HPP
#define AIRPLAY_HOOKS_HPP

#include <Headers/kern_patcher.hpp>

#include "airplay_policy.hpp"

namespace airplay {

struct Config {
	char spoofModel[kMaxModelLength + 1];
	bool debugEnabled;
};

struct HookDiagnostics {
	const char *status;
	const char *oidSource;
	const char *routeMode;
	bool sysctlRootMatch;
	bool hwNodeFound;
	bool oidFound;
	bool oidHandlerFound;
	int32_t routeError;
	bool hookInstalled;
};

void configure(const Config &cfg) noexcept;
bool hookHwModelSysctl(KernelPatcher &patcher, HookDiagnostics *outDiag = nullptr);

} // namespace airplay

#endif // AIRPLAY_HOOKS_HPP
