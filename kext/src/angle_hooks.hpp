// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef ANGLE_METAL_FIXUP_HOOKS_HPP
#define ANGLE_METAL_FIXUP_HOOKS_HPP

#include <Headers/kern_patcher.hpp>

namespace angle {

struct Config {
	bool modelGateEnabled;
	bool debugEnabled;
};

void configure(const Config &cfg) noexcept;
bool hookMacIokitCheckGetProperty(KernelPatcher &patcher);

} // namespace angle

#endif // ANGLE_METAL_FIXUP_HOOKS_HPP
