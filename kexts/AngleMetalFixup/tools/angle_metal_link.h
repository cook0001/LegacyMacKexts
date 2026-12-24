// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef ANGLE_METAL_LINK_H
#define ANGLE_METAL_LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum AngleLinkError {
	ANGLE_LINK_OK = 0,
	ANGLE_LINK_ALREADY_PRESENT = 1,
	ANGLE_LINK_NOT_FOUND = 2,
	ANGLE_LINK_ERR_INVALID_ARG = -1,
	ANGLE_LINK_ERR_IO = -2,
	ANGLE_LINK_ERR_NOT_MACHO = -3,
	ANGLE_LINK_ERR_NO_X86_64 = -4,
	ANGLE_LINK_ERR_CORRUPT_HEADER = -5,
	ANGLE_LINK_ERR_NO_HEADER_SPACE = -6,
	ANGLE_LINK_ERR_CONFLICTING_CMD = -7,
	ANGLE_LINK_ERR_CODESIGN = -8
} AngleLinkError;

typedef struct AngleLinkStatus {
	bool is_fat;
	uint32_t filetype;
	uint64_t slice_offset;
	uint64_t slice_size;
	uint32_t ncmds;
	uint32_t sizeofcmds;
	uint64_t min_data_offset;
	uint64_t header_slack;
	uint32_t needed_cmdsize;
	bool dylib_linked;
	uint32_t linked_cmd;
} AngleLinkStatus;

const char *angle_link_strerror(AngleLinkError err);
const char *angle_link_filetype_name(uint32_t filetype);

// Pure in-memory Mach-O operations (no filesystem or codesign side effects).
AngleLinkError angle_link_inspect_buffer(
	const uint8_t *buf,
	size_t len,
	const char *dylib_path,
	AngleLinkStatus *out_status
);

AngleLinkError angle_link_add_buffer(
	uint8_t *buf,
	size_t len,
	const char *dylib_path,
	uint32_t current_version,
	uint32_t compat_version
);

AngleLinkError angle_link_remove_buffer(
	uint8_t *buf,
	size_t len,
	const char *dylib_path
);

// File-level operations with atomic temp-file write and optional ad-hoc codesign.
AngleLinkError angle_link_status_file(
	const char *binary_path,
	const char *dylib_path,
	AngleLinkStatus *out_status
);

AngleLinkError angle_link_add_file(
	const char *binary_path,
	const char *dylib_path,
	bool run_codesign,
	const char *codesign_identifier
);

AngleLinkError angle_link_remove_file(
	const char *binary_path,
	const char *dylib_path,
	bool run_codesign,
	const char *codesign_identifier
);

#ifdef __cplusplus
}
#endif

#endif // ANGLE_METAL_LINK_H
