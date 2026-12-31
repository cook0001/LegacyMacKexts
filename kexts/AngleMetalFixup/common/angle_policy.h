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

// Default ANGLE Metal environment override string applied once per browser process
// with overwrite = 0 so explicit user settings take precedence.
extern const char kAngleDisabledFeaturesDefault[];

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

// Returns true if model matches any Apple T2 Mac SMBIOS identifier.
bool angle_is_t2_model(const char *model);

// Returns true if board_id matches any Apple T2 Mac board-id.
bool angle_is_t2_board_id(const char *board_id);

// Returns true if model falls strictly below ANGLE's pre-2016 Metal cutoff.
// Fails closed (false) on NULL, empty, malformed, T2, MacPro, or 2016+ models.
bool angle_is_smbios_blacklisted(const char *model);

// Prefers a length-bounded IODeviceTree string over Lilu's BaseDeviceInfo copy
// to avoid Lilu's UTF-16LE /efi/platform Model over-read bug when non-NUL-terminated.
const char *angle_select_dt_or_lilu_string(const char *dt_val, const char *lilu_val);

// Kernel startup gate: returns true only on non-T2 hardware without a T2
// bridge-model property whose SMBIOS model is blacklisted by ANGLE.
bool angle_should_activate_kernel_hook(const char *model,
                                       const char *board_id,
                                       bool has_bridge_model);

#ifdef __cplusplus
}
#endif

#endif // ANGLE_METAL_POLICY_H
