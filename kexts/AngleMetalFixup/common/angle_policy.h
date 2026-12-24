// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef ANGLE_METAL_POLICY_H
#define ANGLE_METAL_POLICY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum AngleDeviceKind {
	ANGLE_DEVICE_OTHER = 0,
	ANGLE_DEVICE_INTEL_MAC1 = 1,
	ANGLE_DEVICE_KEPLER = 2
} AngleDeviceKind;

// Default ANGLE Metal environment override strings applied once per browser process
// with overwrite = 0 so explicit user settings take precedence.
extern const char kAngleDisabledFeaturesDefault[];
extern const char kAngleEnabledFeaturesDefault[];

// Returns the final path component of path without allocating, or "" if NULL.
const char *angle_path_basename(const char *path);

// Kernel-side SMBIOS gate predicate for IOPlatformExpertDevice:model queries.
bool angle_is_smbios_gated_process(const char *proc_name);

// Userspace Metal compatibility predicate for libAngleMetalCompat.dylib.
// Intentionally narrower than SMBIOS gating so AppKit browser UI processes and
// system daemons (such as WindowServer) remain unmodified.
bool angle_is_metal_compat_process(const char *proc_name);

// Caller image allowlist for MTLGPUFamilyMac2 promotion inside browser processes.
// Matches Chromium/Electron framework bundles, ANGLE shared libraries, WebCore,
// and QtWebEngineCore while excluding system frameworks, WebGPU.framework, and XUL.
bool angle_is_angle_caller_image(const char *image_path);

// Classifies an Objective-C MTLDevice subclass name so dual-GPU hosts apply Mac1
// compatibility only to the affected Intel/Kepler device instances.
AngleDeviceKind angle_classify_device_class(const char *objc_class_name);

// Power-of-10 / initial milestone throttle for debug diagnostics.
bool angle_should_log_milestone(uint64_t count);

#ifdef __cplusplus
}
#endif

#endif // ANGLE_METAL_POLICY_H
