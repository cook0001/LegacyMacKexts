// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef ANGLE_METAL_COMPAT_H
#define ANGLE_METAL_COMPAT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ANGLE_METAL_COMPAT_DEFAULT_INSTALL_PATH \
	"/System/Library/PrivateFrameworks/libAngleMetalCompat.dylib"

// Environment variable kill switch (set to "1" to skip constructor installation).
#define ANGLE_METAL_COMPAT_DISABLE_ENV "ANGLE_METAL_COMPAT_DISABLE"

// Environment variable debug switch (set to "1" to log runtime decisions to stderr).
#define ANGLE_METAL_COMPAT_DEBUG_ENV "ANGLE_METAL_COMPAT_DEBUG"

#if defined(__GNUC__) || defined(__clang__)
#define ANGLE_COMPAT_API __attribute__((visibility("default")))
#else
#define ANGLE_COMPAT_API
#endif

// Installs ANGLE env defaults, per-device MTLGPUFamilyMac2 scoping on _MTLDevice,
// and conditional MTLCompileOptionsInternal math fallbacks when proc_name matches
// angle_is_metal_compat_process(). Idempotent and thread-safe.
ANGLE_COMPAT_API bool angle_metal_compat_install_for_process(const char *proc_name);

// Parameterized entrypoint for runtime tests targeting isolated mock ObjC classes
// without mutating process-wide Metal framework classes.
ANGLE_COMPAT_API bool angle_metal_compat_install_for_classes(
	const char *proc_name,
	const char *device_class_name,
	const char *compile_options_class_name
);

ANGLE_COMPAT_API bool angle_metal_compat_is_installed(void);
ANGLE_COMPAT_API const char *angle_metal_compat_version(void);

#ifdef __cplusplus
}
#endif

#endif // ANGLE_METAL_COMPAT_H
