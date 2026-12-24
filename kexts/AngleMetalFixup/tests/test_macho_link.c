// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "angle_metal_compat.h"
#include "angle_metal_link.h"

#include <assert.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void write_be32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint8_t *build_synth_macho(
	uint32_t first_sect_off,
	uint32_t extra_dylib_cmd,
	const char *extra_dylib_path,
	size_t *out_len
) {
	const size_t total = 0x2000;
	uint8_t *buf = (uint8_t *)calloc(1, total);
	assert(buf != NULL);

	struct segment_command_64 seg;
	memset(&seg, 0, sizeof(seg));
	seg.cmd = LC_SEGMENT_64;
	seg.cmdsize = sizeof(struct segment_command_64) + sizeof(struct section_64);
	memcpy(seg.segname, "__TEXT", 6);
	seg.vmsize = total;
	seg.filesize = total;
	seg.maxprot = 5;
	seg.initprot = 5;
	seg.nsects = 1;

	struct section_64 sect;
	memset(&sect, 0, sizeof(sect));
	memcpy(sect.sectname, "__text", 6);
	memcpy(sect.segname, "__TEXT", 6);
	sect.addr = first_sect_off;
	sect.size = 0x100;
	sect.offset = first_sect_off;

	uint32_t ncmds = 1;
	uint32_t sizeofcmds = seg.cmdsize;
	size_t cursor = sizeof(struct mach_header_64);
	memcpy(buf + cursor, &seg, sizeof(seg));
	cursor += sizeof(seg);
	memcpy(buf + cursor, &sect, sizeof(sect));
	cursor += sizeof(sect);

	if (extra_dylib_path != NULL) {
		const size_t raw = sizeof(struct dylib_command) + strlen(extra_dylib_path) + 1;
		const uint32_t csz = (uint32_t)((raw + 7U) & ~(size_t)7U);
		struct dylib_command dc;
		memset(&dc, 0, sizeof(dc));
		dc.cmd = extra_dylib_cmd;
		dc.cmdsize = csz;
		dc.dylib.name.offset = sizeof(dc);
		dc.dylib.timestamp = 2;
		memcpy(buf + cursor, &dc, sizeof(dc));
		memcpy(buf + cursor + sizeof(dc), extra_dylib_path, strlen(extra_dylib_path) + 1);
		cursor += csz;
		sizeofcmds += csz;
		ncmds += 1;
	}

	struct mach_header_64 mh;
	memset(&mh, 0, sizeof(mh));
	mh.magic = MH_MAGIC_64;
	mh.cputype = CPU_TYPE_X86_64;
	mh.cpusubtype = CPU_SUBTYPE_X86_64_ALL;
	mh.filetype = MH_BUNDLE;
	mh.ncmds = ncmds;
	mh.sizeofcmds = sizeofcmds;
	memcpy(buf, &mh, sizeof(mh));

	memset(buf + first_sect_off, 0x90, 0x100);
	*out_len = total;
	return buf;
}

static void test_thin_add_remove_roundtrip(void) {
	const char *dylib = ANGLE_METAL_COMPAT_DEFAULT_INSTALL_PATH;
	size_t len = 0;
	uint8_t *orig = build_synth_macho(0x1000, 0, NULL, &len);
	uint8_t *work = (uint8_t *)malloc(len);
	assert(work != NULL);
	memcpy(work, orig, len);

	AngleLinkStatus st;
	assert(angle_link_inspect_buffer(work, len, dylib, &st) == ANGLE_LINK_OK);
	assert(!st.is_fat);
	assert(st.filetype == MH_BUNDLE);
	assert(!st.dylib_linked);
	assert(st.min_data_offset == 0x1000);
	assert(st.header_slack >= st.needed_cmdsize);

	assert(angle_link_add_buffer(work, len, dylib, 0x100, 0x100) == ANGLE_LINK_OK);
	assert(angle_link_inspect_buffer(work, len, dylib, &st) == ANGLE_LINK_OK);
	assert(st.dylib_linked);
	assert(st.linked_cmd == LC_LOAD_WEAK_DYLIB);
	assert(st.ncmds == 2);

	// Second add must be idempotent.
	assert(angle_link_add_buffer(work, len, dylib, 0x100, 0x100) == ANGLE_LINK_ALREADY_PRESENT);

	// Remove must restore exact original Mach-O bytes.
	assert(angle_link_remove_buffer(work, len, dylib) == ANGLE_LINK_OK);
	assert(memcmp(work, orig, len) == 0);
	assert(angle_link_remove_buffer(work, len, dylib) == ANGLE_LINK_NOT_FOUND);

	free(orig);
	free(work);
}

static void test_slack_and_conflict_errors(void) {
	const char *dylib = ANGLE_METAL_COMPAT_DEFAULT_INSTALL_PATH;
	size_t len = 0;

	// Tight header: section starts immediately after header + LC_SEGMENT_64 (32 + 152 = 184).
	uint8_t *tight = build_synth_macho(0xC0, 0, NULL, &len);
	assert(angle_link_add_buffer(tight, len, dylib, 0x100, 0x100) == ANGLE_LINK_ERR_NO_HEADER_SPACE);
	free(tight);

	// Existing strong LC_LOAD_DYLIB for the same path must fail with CONFLICTING_CMD.
	uint8_t *conflict = build_synth_macho(0x1000, LC_LOAD_DYLIB, dylib, &len);
	assert(angle_link_add_buffer(conflict, len, dylib, 0x100, 0x100) == ANGLE_LINK_ERR_CONFLICTING_CMD);
	assert(angle_link_remove_buffer(conflict, len, dylib) == ANGLE_LINK_ERR_CONFLICTING_CMD);
	free(conflict);

	// Non-Mach-O rejected.
	uint8_t junk[64] = { 0x7F, 'E', 'L', 'F' };
	AngleLinkStatus st;
	assert(angle_link_inspect_buffer(junk, sizeof(junk), dylib, &st) == ANGLE_LINK_ERR_NOT_MACHO);
}

static void test_fat_binary_preserves_other_slice(void) {
	const char *dylib = "/System/Library/PrivateFrameworks/libAngleMetalCompat.dylib";
	size_t x64_len = 0;
	uint8_t *x64_slice = build_synth_macho(0x1000, 0, NULL, &x64_len);

	const size_t arm_off = 0x1000;
	const size_t arm_len = 0x1000;
	const size_t x64_off = 0x2000;
	const size_t fat_len = x64_off + x64_len;
	uint8_t *fat = (uint8_t *)calloc(1, fat_len);
	assert(fat != NULL);

	write_be32(fat + 0, FAT_MAGIC);
	write_be32(fat + 4, 2);

	// Entry 0: arm64 dummy slice filled with sentinel pattern.
	write_be32(fat + 8, CPU_TYPE_ARM64);
	write_be32(fat + 12, CPU_SUBTYPE_ARM64_ALL);
	write_be32(fat + 16, (uint32_t)arm_off);
	write_be32(fat + 20, (uint32_t)arm_len);
	write_be32(fat + 24, 12);
	memset(fat + arm_off, 0xA5, arm_len);

	// Entry 1: x86_64 slice.
	write_be32(fat + 28, CPU_TYPE_X86_64);
	write_be32(fat + 32, CPU_SUBTYPE_X86_64_ALL);
	write_be32(fat + 36, (uint32_t)x64_off);
	write_be32(fat + 40, (uint32_t)x64_len);
	write_be32(fat + 44, 12);
	memcpy(fat + x64_off, x64_slice, x64_len);

	AngleLinkStatus st;
	assert(angle_link_inspect_buffer(fat, fat_len, dylib, &st) == ANGLE_LINK_OK);
	assert(st.is_fat);
	assert(st.slice_offset == x64_off);
	assert(!st.dylib_linked);

	assert(angle_link_add_buffer(fat, fat_len, dylib, 0x100, 0x100) == ANGLE_LINK_OK);
	assert(angle_link_inspect_buffer(fat, fat_len, dylib, &st) == ANGLE_LINK_OK);
	assert(st.dylib_linked);

	// Verify arm64 slice was never touched.
	for (size_t i = 0; i < arm_len; ++i)
		assert(fat[arm_off + i] == 0xA5);

	assert(angle_link_remove_buffer(fat, fat_len, dylib) == ANGLE_LINK_OK);
	assert(memcmp(fat + x64_off, x64_slice, x64_len) == 0);

	free(fat);
	free(x64_slice);
}

static void test_file_roundtrip(void) {
	char tmp_path[] = "/tmp/amf_macho_test.XXXXXX";
	int fd = mkstemp(tmp_path);
	assert(fd >= 0);

	size_t len = 0;
	uint8_t *orig = build_synth_macho(0x1000, 0, NULL, &len);
	assert(write(fd, orig, len) == (ssize_t)len);
	assert(fchmod(fd, 0755) == 0);
	close(fd);

	const char *dylib = ANGLE_METAL_COMPAT_DEFAULT_INSTALL_PATH;
	AngleLinkStatus st;
	assert(angle_link_status_file(tmp_path, dylib, &st) == ANGLE_LINK_OK);
	assert(!st.dylib_linked);

	assert(angle_link_add_file(tmp_path, dylib, false, NULL) == ANGLE_LINK_OK);
	assert(angle_link_status_file(tmp_path, dylib, &st) == ANGLE_LINK_OK);
	assert(st.dylib_linked);

	struct stat sb;
	assert(stat(tmp_path, &sb) == 0);
	assert((sb.st_mode & 0777) == 0755);

	assert(angle_link_remove_file(tmp_path, dylib, false, NULL) == ANGLE_LINK_OK);
	assert(angle_link_status_file(tmp_path, dylib, &st) == ANGLE_LINK_OK);
	assert(!st.dylib_linked);

	unlink(tmp_path);
	free(orig);
}

int main(void) {
	test_thin_add_remove_roundtrip();
	test_slack_and_conflict_errors();
	test_fat_binary_preserves_other_slice();
	test_file_roundtrip();
	puts("test_macho_link passed.");
	return 0;
}
