// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef KEPLER_HOOKS_HPP
#define KEPLER_HOOKS_HPP

#include <Headers/kern_patcher.hpp>

#include "kepler_policy.hpp"

namespace kepler {

void configure(const Config &cfg) noexcept;
bool hookIOAcceleratorFamily2(KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size);

} // namespace kepler

#endif // KEPLER_HOOKS_HPP
