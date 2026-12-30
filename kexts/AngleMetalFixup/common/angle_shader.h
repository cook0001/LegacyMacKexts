// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef ANGLE_METAL_SHADER_H
#define ANGLE_METAL_SHADER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
	ANGLE_SHADER_REWRITE_NONE = 0u,
	// Replace metal::unpack_{snorm,unorm}4x8_to_float calls with bitwise helpers
	// to work around Intel Mac1 (libIGIL-Metal) vertex-shader constant-buffer miscompiles.
	ANGLE_SHADER_REWRITE_UNPACK_4X8 = 1u << 0,
	// Strip [[max_total_threads_per_threadgroup(N)]] occupancy attributes rejected by
	// Monterey-era Metal 3802 libGPUCompilerImpl backends on Intel Mac1 and Kepler.
	ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS = 1u << 1,
};

// Rewrites Metal Shading Language (MSL) source according to flags.
// Returns a newly malloc()'d NUL-terminated buffer when at least one transformation
// was applied (caller must free()), or NULL when source is unchanged, NULL, or on OOM.
// When returning non-NULL, out_len (if non-NULL) receives byte length excluding NUL and
// out_applied_flags (if non-NULL) receives the bitmask of transformations applied.
char *angle_rewrite_metal_shader_source(
	const char *source,
	unsigned int flags,
	size_t *out_len,
	unsigned int *out_applied_flags
);

#ifdef __cplusplus
}
#endif

#endif // ANGLE_METAL_SHADER_H
