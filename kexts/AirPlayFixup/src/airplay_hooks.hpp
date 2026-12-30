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

void configure(const Config &cfg) noexcept;
bool hookHwModelSysctl(KernelPatcher &patcher);

} // namespace airplay

#endif // AIRPLAY_HOOKS_HPP
