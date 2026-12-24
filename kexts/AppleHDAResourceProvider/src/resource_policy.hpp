// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef APPLEHDA_RESOURCE_POLICY_HPP
#define APPLEHDA_RESOURCE_POLICY_HPP

#include <stddef.h>
#include <stdint.h>

namespace hda_resource {

inline constexpr const char kAppleHDABundleId[] = "com.apple.driver.AppleHDA";
inline constexpr const char kRootMountProbeDir[] = "/System/Library/Extensions";
inline constexpr const char kResourceBaseDir[] =
	"/System/Library/Extensions/AppleHDA.kext/Contents/Resources";

inline constexpr uint32_t kTagBase = 0x48440000U;
inline constexpr uint32_t kTagEnd = 0x48450000U;

// Largest AppleHDA layout/Platforms .xml.zlib is ~30 KiB; 2 MiB bounds kernel allocation.
inline constexpr size_t kMaxResourceBytes = 2U * 1024U * 1024U;
inline constexpr size_t kMaxResourceNameLen = 127U;
inline constexpr size_t kMaxPathLen = 256U;

bool isAppleHDABundleId(const char *kextIdentifier);
bool isValidResourceName(const char *resourceName);
bool buildResourcePath(const char *resourceName, char *outPath, size_t outPathSize);
bool isLocalResourceTag(uint32_t tag);
uint32_t nextTag(uint32_t current);

} // namespace hda_resource

#endif // APPLEHDA_RESOURCE_POLICY_HPP
