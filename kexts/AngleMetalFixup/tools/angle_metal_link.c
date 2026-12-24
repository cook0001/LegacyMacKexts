// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "angle_metal_link.h"
#include "angle_policy.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static const uint32_t kDefaultDylibVersion = 0x00000100U; // 0.1.0
static const uint32_t kDylibTimestamp = 2U;

static uint32_t read_be32(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) |
	       ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) |
	       (uint32_t)p[3];
}

static uint64_t read_be64(const uint8_t *p) {
	return ((uint64_t)read_be32(p) << 32) | (uint64_t)read_be32(p + 4);
}

static uint32_t aligned_dylib_cmdsize(const char *dylib_path) {
	const size_t raw = sizeof(struct dylib_command) + strlen(dylib_path) + 1;
	const size_t aligned = (raw + 7U) & ~(size_t)7U;
	return (aligned <= UINT32_MAX) ? (uint32_t)aligned : 0U;
}

static bool is_dylib_load_cmd(uint32_t cmd) {
	return cmd == LC_LOAD_DYLIB ||
	       cmd == LC_LOAD_WEAK_DYLIB ||
	       cmd == LC_REEXPORT_DYLIB ||
	       cmd == LC_LAZY_LOAD_DYLIB ||
	       cmd == LC_LOAD_UPWARD_DYLIB;
}

static AngleLinkError locate_x86_64_slice(
	const uint8_t *buf,
	size_t len,
	bool *out_is_fat,
	uint64_t *out_off,
	uint64_t *out_size
) {
	if (len < sizeof(struct mach_header_64))
		return ANGLE_LINK_ERR_NOT_MACHO;

	const uint32_t magic_be = read_be32(buf);
	if (magic_be == FAT_MAGIC || magic_be == FAT_MAGIC_64) {
		const bool is_fat64 = (magic_be == FAT_MAGIC_64);
		const uint32_t nfat = read_be32(buf + 4);
		const size_t entry_sz = is_fat64 ? sizeof(struct fat_arch_64) : sizeof(struct fat_arch);
		if (nfat == 0 || (uint64_t)nfat > (len - 8) / entry_sz)
			return ANGLE_LINK_ERR_CORRUPT_HEADER;

		bool found = false;
		uint64_t chosen_off = 0;
		uint64_t chosen_sz = 0;
		for (uint32_t i = 0; i < nfat; ++i) {
			const uint8_t *ent = buf + 8 + (size_t)i * entry_sz;
			const uint32_t cputype = read_be32(ent);
			const uint32_t subtype = read_be32(ent + 4) & CPU_SUBTYPE_MASK;
			const uint64_t slice_off = is_fat64 ? read_be64(ent + 8) : (uint64_t)read_be32(ent + 8);
			const uint64_t slice_sz = is_fat64 ? read_be64(ent + 16) : (uint64_t)read_be32(ent + 12);
			if (cputype != CPU_TYPE_X86_64)
				continue;
			if (slice_off > len || slice_sz > len - slice_off || slice_sz < sizeof(struct mach_header_64))
				return ANGLE_LINK_ERR_CORRUPT_HEADER;
			// Prefer baseline x86_64 over x86_64h when both are present.
			if (!found || subtype != CPU_SUBTYPE_X86_64_H) {
				found = true;
				chosen_off = slice_off;
				chosen_sz = slice_sz;
				if (subtype != CPU_SUBTYPE_X86_64_H)
					break;
			}
		}
		if (!found)
			return ANGLE_LINK_ERR_NO_X86_64;
		*out_is_fat = true;
		*out_off = chosen_off;
		*out_size = chosen_sz;
		return ANGLE_LINK_OK;
	}

	struct mach_header_64 mh;
	memcpy(&mh, buf, sizeof(mh));
	if (mh.magic != MH_MAGIC_64)
		return ANGLE_LINK_ERR_NOT_MACHO;
	if (mh.cputype != CPU_TYPE_X86_64)
		return ANGLE_LINK_ERR_NO_X86_64;

	*out_is_fat = false;
	*out_off = 0;
	*out_size = len;
	return ANGLE_LINK_OK;
}

static void record_min_offset(uint64_t *min_off, uint64_t candidate) {
	if (candidate > 0 && candidate < *min_off)
		*min_off = candidate;
}

typedef struct SliceScan {
	AngleLinkStatus status;
	bool found_dylib;
	uint32_t match_off;
	uint32_t match_size;
	uint32_t match_cmd;
} SliceScan;

static AngleLinkError scan_slice(
	const uint8_t *buf,
	size_t len,
	const char *dylib_path,
	SliceScan *out_scan
) {
	if (buf == NULL || dylib_path == NULL || dylib_path[0] == '\0' || out_scan == NULL)
		return ANGLE_LINK_ERR_INVALID_ARG;

	memset(out_scan, 0, sizeof(*out_scan));

	const uint32_t needed = aligned_dylib_cmdsize(dylib_path);
	if (needed == 0)
		return ANGLE_LINK_ERR_INVALID_ARG;

	bool is_fat = false;
	uint64_t slice_off = 0;
	uint64_t slice_sz = 0;
	AngleLinkError err = locate_x86_64_slice(buf, len, &is_fat, &slice_off, &slice_sz);
	if (err != ANGLE_LINK_OK)
		return err;

	const uint8_t *slice = buf + slice_off;
	struct mach_header_64 mh;
	memcpy(&mh, slice, sizeof(mh));
	if (mh.magic != MH_MAGIC_64 || mh.cputype != CPU_TYPE_X86_64)
		return ANGLE_LINK_ERR_CORRUPT_HEADER;

	const uint64_t hdr_end = (uint64_t)sizeof(struct mach_header_64) + (uint64_t)mh.sizeofcmds;
	if (hdr_end > slice_sz)
		return ANGLE_LINK_ERR_CORRUPT_HEADER;

	uint64_t min_data_off = slice_sz;
	uint64_t off = sizeof(struct mach_header_64);

	for (uint32_t i = 0; i < mh.ncmds; ++i) {
		if (off + sizeof(struct load_command) > hdr_end)
			return ANGLE_LINK_ERR_CORRUPT_HEADER;

		struct load_command lc;
		memcpy(&lc, slice + off, sizeof(lc));
		if (lc.cmdsize < sizeof(struct load_command) ||
		    (lc.cmdsize % 8U) != 0 ||
		    off + lc.cmdsize > hdr_end) {
			return ANGLE_LINK_ERR_CORRUPT_HEADER;
		}

		if (lc.cmd == LC_SEGMENT_64) {
			if (lc.cmdsize < sizeof(struct segment_command_64))
				return ANGLE_LINK_ERR_CORRUPT_HEADER;
			struct segment_command_64 seg;
			memcpy(&seg, slice + off, sizeof(seg));
			const uint64_t sects_bytes = (uint64_t)seg.nsects * sizeof(struct section_64);
			if (sizeof(struct segment_command_64) + sects_bytes > lc.cmdsize)
				return ANGLE_LINK_ERR_CORRUPT_HEADER;

			if (seg.filesize > 0 && seg.fileoff > 0)
				record_min_offset(&min_data_off, seg.fileoff);

			for (uint32_t s = 0; s < seg.nsects; ++s) {
				struct section_64 sect;
				memcpy(
					&sect,
					slice + off + sizeof(struct segment_command_64) + (size_t)s * sizeof(struct section_64),
					sizeof(sect)
				);
				const uint32_t stype = sect.flags & SECTION_TYPE;
				if (sect.size > 0 &&
				    sect.offset > 0 &&
				    stype != S_ZEROFILL &&
				    stype != S_GB_ZEROFILL &&
				    stype != S_THREAD_LOCAL_ZEROFILL) {
					record_min_offset(&min_data_off, sect.offset);
				}
			}
		} else if (lc.cmd == LC_SYMTAB) {
			if (lc.cmdsize < sizeof(struct symtab_command))
				return ANGLE_LINK_ERR_CORRUPT_HEADER;
			struct symtab_command sym;
			memcpy(&sym, slice + off, sizeof(sym));
			if (sym.nsyms > 0)
				record_min_offset(&min_data_off, sym.symoff);
			if (sym.strsize > 0)
				record_min_offset(&min_data_off, sym.stroff);
		} else if (lc.cmd == LC_DYSYMTAB) {
			if (lc.cmdsize < sizeof(struct dysymtab_command))
				return ANGLE_LINK_ERR_CORRUPT_HEADER;
			struct dysymtab_command dsym;
			memcpy(&dsym, slice + off, sizeof(dsym));
			if (dsym.ntoc > 0)
				record_min_offset(&min_data_off, dsym.tocoff);
			if (dsym.nmodtab > 0)
				record_min_offset(&min_data_off, dsym.modtaboff);
			if (dsym.nextrefsyms > 0)
				record_min_offset(&min_data_off, dsym.extrefsymoff);
			if (dsym.nindirectsyms > 0)
				record_min_offset(&min_data_off, dsym.indirectsymoff);
			if (dsym.nextrel > 0)
				record_min_offset(&min_data_off, dsym.extreloff);
			if (dsym.nlocrel > 0)
				record_min_offset(&min_data_off, dsym.locreloff);
		} else if (lc.cmd == LC_DYLD_INFO || lc.cmd == LC_DYLD_INFO_ONLY) {
			if (lc.cmdsize < sizeof(struct dyld_info_command))
				return ANGLE_LINK_ERR_CORRUPT_HEADER;
			struct dyld_info_command di;
			memcpy(&di, slice + off, sizeof(di));
			if (di.rebase_size > 0)
				record_min_offset(&min_data_off, di.rebase_off);
			if (di.bind_size > 0)
				record_min_offset(&min_data_off, di.bind_off);
			if (di.weak_bind_size > 0)
				record_min_offset(&min_data_off, di.weak_bind_off);
			if (di.lazy_bind_size > 0)
				record_min_offset(&min_data_off, di.lazy_bind_off);
			if (di.export_size > 0)
				record_min_offset(&min_data_off, di.export_off);
		} else if (lc.cmd == LC_CODE_SIGNATURE ||
		           lc.cmd == LC_FUNCTION_STARTS ||
		           lc.cmd == LC_DATA_IN_CODE ||
		           lc.cmd == LC_DYLD_EXPORTS_TRIE ||
		           lc.cmd == LC_DYLD_CHAINED_FIXUPS) {
			if (lc.cmdsize < sizeof(struct linkedit_data_command))
				return ANGLE_LINK_ERR_CORRUPT_HEADER;
			struct linkedit_data_command ld;
			memcpy(&ld, slice + off, sizeof(ld));
			if (ld.datasize > 0)
				record_min_offset(&min_data_off, ld.dataoff);
		} else if (is_dylib_load_cmd(lc.cmd)) {
			if (lc.cmdsize < sizeof(struct dylib_command))
				return ANGLE_LINK_ERR_CORRUPT_HEADER;
			struct dylib_command dc;
			memcpy(&dc, slice + off, sizeof(dc));
			const uint32_t name_off = dc.dylib.name.offset;
			if (name_off < sizeof(struct dylib_command) || name_off >= lc.cmdsize)
				return ANGLE_LINK_ERR_CORRUPT_HEADER;
			const char *name_ptr = (const char *)(slice + off + name_off);
			const size_t max_name = lc.cmdsize - name_off;
			const void *nul = memchr(name_ptr, '\0', max_name);
			if (nul == NULL)
				return ANGLE_LINK_ERR_CORRUPT_HEADER;
			if (strcmp(name_ptr, dylib_path) == 0 && !out_scan->found_dylib) {
				out_scan->found_dylib = true;
				out_scan->match_off = (uint32_t)off;
				out_scan->match_size = lc.cmdsize;
				out_scan->match_cmd = lc.cmd;
			}
		}

		off += lc.cmdsize;
	}

	if (off != hdr_end)
		return ANGLE_LINK_ERR_CORRUPT_HEADER;

	out_scan->status.is_fat = is_fat;
	out_scan->status.filetype = mh.filetype;
	out_scan->status.slice_offset = slice_off;
	out_scan->status.slice_size = slice_sz;
	out_scan->status.ncmds = mh.ncmds;
	out_scan->status.sizeofcmds = mh.sizeofcmds;
	out_scan->status.min_data_offset = min_data_off;
	out_scan->status.header_slack = (min_data_off > hdr_end) ? (min_data_off - hdr_end) : 0;
	out_scan->status.needed_cmdsize = needed;
	out_scan->status.dylib_linked = out_scan->found_dylib;
	out_scan->status.linked_cmd = out_scan->match_cmd;
	return ANGLE_LINK_OK;
}

const char *angle_link_strerror(AngleLinkError err) {
	switch (err) {
		case ANGLE_LINK_OK: return "ok";
		case ANGLE_LINK_ALREADY_PRESENT: return "dylib already linked";
		case ANGLE_LINK_NOT_FOUND: return "dylib load command not found";
		case ANGLE_LINK_ERR_INVALID_ARG: return "invalid argument";
		case ANGLE_LINK_ERR_IO: return "filesystem I/O error";
		case ANGLE_LINK_ERR_NOT_MACHO: return "not a 64-bit Mach-O binary";
		case ANGLE_LINK_ERR_NO_X86_64: return "no x86_64 slice present";
		case ANGLE_LINK_ERR_CORRUPT_HEADER: return "corrupt or truncated Mach-O load commands";
		case ANGLE_LINK_ERR_NO_HEADER_SPACE: return "insufficient Mach-O header slack";
		case ANGLE_LINK_ERR_CONFLICTING_CMD: return "dylib already linked with a non-weak load command";
		case ANGLE_LINK_ERR_CODESIGN: return "codesign re-signing failed";
	}
	return "unknown error";
}

const char *angle_link_filetype_name(uint32_t filetype) {
	switch (filetype) {
		case MH_EXECUTE: return "MH_EXECUTE";
		case MH_DYLIB: return "MH_DYLIB";
		case MH_BUNDLE: return "MH_BUNDLE";
		case MH_KEXT_BUNDLE: return "MH_KEXT_BUNDLE";
		default: return "OTHER";
	}
}

AngleLinkError angle_link_inspect_buffer(
	const uint8_t *buf,
	size_t len,
	const char *dylib_path,
	AngleLinkStatus *out_status
) {
	if (out_status == NULL)
		return ANGLE_LINK_ERR_INVALID_ARG;
	SliceScan scan;
	AngleLinkError err = scan_slice(buf, len, dylib_path, &scan);
	if (err != ANGLE_LINK_OK)
		return err;
	*out_status = scan.status;
	return ANGLE_LINK_OK;
}

AngleLinkError angle_link_add_buffer(
	uint8_t *buf,
	size_t len,
	const char *dylib_path,
	uint32_t current_version,
	uint32_t compat_version
) {
	SliceScan scan;
	AngleLinkError err = scan_slice(buf, len, dylib_path, &scan);
	if (err != ANGLE_LINK_OK)
		return err;

	if (scan.found_dylib) {
		if (scan.match_cmd == LC_LOAD_WEAK_DYLIB)
			return ANGLE_LINK_ALREADY_PRESENT;
		return ANGLE_LINK_ERR_CONFLICTING_CMD;
	}

	if (scan.status.header_slack < scan.status.needed_cmdsize)
		return ANGLE_LINK_ERR_NO_HEADER_SPACE;

	uint8_t *slice = buf + scan.status.slice_offset;
	struct mach_header_64 mh;
	memcpy(&mh, slice, sizeof(mh));

	const uint64_t insert_off = (uint64_t)sizeof(struct mach_header_64) + (uint64_t)mh.sizeofcmds;
	const uint32_t cmdsize = scan.status.needed_cmdsize;

	memset(slice + insert_off, 0, cmdsize);

	struct dylib_command dc;
	memset(&dc, 0, sizeof(dc));
	dc.cmd = LC_LOAD_WEAK_DYLIB;
	dc.cmdsize = cmdsize;
	dc.dylib.name.offset = sizeof(struct dylib_command);
	dc.dylib.timestamp = kDylibTimestamp;
	dc.dylib.current_version = current_version;
	dc.dylib.compatibility_version = compat_version;

	memcpy(slice + insert_off, &dc, sizeof(dc));
	memcpy(slice + insert_off + sizeof(dc), dylib_path, strlen(dylib_path) + 1);

	mh.ncmds += 1;
	mh.sizeofcmds += cmdsize;
	memcpy(slice, &mh, sizeof(mh));
	return ANGLE_LINK_OK;
}

AngleLinkError angle_link_remove_buffer(
	uint8_t *buf,
	size_t len,
	const char *dylib_path
) {
	SliceScan scan;
	AngleLinkError err = scan_slice(buf, len, dylib_path, &scan);
	if (err != ANGLE_LINK_OK)
		return err;

	if (!scan.found_dylib)
		return ANGLE_LINK_NOT_FOUND;

	if (scan.match_cmd != LC_LOAD_WEAK_DYLIB)
		return ANGLE_LINK_ERR_CONFLICTING_CMD;

	uint8_t *slice = buf + scan.status.slice_offset;
	struct mach_header_64 mh;
	memcpy(&mh, slice, sizeof(mh));

	const uint64_t hdr_end = (uint64_t)sizeof(struct mach_header_64) + (uint64_t)mh.sizeofcmds;
	const uint64_t tail_start = (uint64_t)scan.match_off + (uint64_t)scan.match_size;
	const uint64_t tail_len = hdr_end - tail_start;

	if (tail_len > 0)
		memmove(slice + scan.match_off, slice + tail_start, (size_t)tail_len);

	memset(slice + (hdr_end - scan.match_size), 0, scan.match_size);

	mh.ncmds -= 1;
	mh.sizeofcmds -= scan.match_size;
	memcpy(slice, &mh, sizeof(mh));
	return ANGLE_LINK_OK;
}

static AngleLinkError read_entire_file(
	const char *path,
	uint8_t **out_buf,
	size_t *out_len,
	mode_t *out_mode
) {
	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return ANGLE_LINK_ERR_IO;

	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
		close(fd);
		return ANGLE_LINK_ERR_IO;
	}

	const size_t size = (size_t)st.st_size;
	uint8_t *buf = (uint8_t *)malloc(size > 0 ? size : 1);
	if (buf == NULL) {
		close(fd);
		return ANGLE_LINK_ERR_IO;
	}

	size_t total = 0;
	while (total < size) {
		const ssize_t n = read(fd, buf + total, size - total);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			free(buf);
			close(fd);
			return ANGLE_LINK_ERR_IO;
		}
		if (n == 0)
			break;
		total += (size_t)n;
	}
	close(fd);

	if (total != size) {
		free(buf);
		return ANGLE_LINK_ERR_IO;
	}

	*out_buf = buf;
	*out_len = size;
	if (out_mode != NULL)
		*out_mode = st.st_mode & 07777;
	return ANGLE_LINK_OK;
}

static bool write_all(int fd, const uint8_t *buf, size_t len) {
	size_t off = 0;
	while (off < len) {
		const ssize_t n = write(fd, buf + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		off += (size_t)n;
	}
	return true;
}

static bool detect_existing_codesign_id(const char *binary_path, char *out_id, size_t out_sz) {
	if (out_id == NULL || out_sz == 0)
		return false;
	out_id[0] = '\0';

	int pipefd[2];
	if (pipe(pipefd) != 0)
		return false;

	posix_spawn_file_actions_t actions;
	if (posix_spawn_file_actions_init(&actions) != 0) {
		close(pipefd[0]);
		close(pipefd[1]);
		return false;
	}
	posix_spawn_file_actions_addclose(&actions, pipefd[0]);
	posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDERR_FILENO);
	posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
	posix_spawn_file_actions_addclose(&actions, pipefd[1]);

	char *const argv[] = {
		(char *)"codesign",
		(char *)"-dv",
		(char *)binary_path,
		NULL
	};

	pid_t pid = 0;
	const int rc = posix_spawn(&pid, "/usr/bin/codesign", &actions, NULL, argv, environ);
	posix_spawn_file_actions_destroy(&actions);
	close(pipefd[1]);

	if (rc != 0) {
		close(pipefd[0]);
		return false;
	}

	char output[4096];
	size_t used = 0;
	while (used + 1 < sizeof(output)) {
		const ssize_t n = read(pipefd[0], output + used, sizeof(output) - 1 - used);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (n == 0)
			break;
		used += (size_t)n;
	}
	close(pipefd[0]);
	output[used] = '\0';

	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return false;

	const char *prefix = "Identifier=";
	const size_t pfx_len = strlen(prefix);
	const char *line = output;
	while (*line != '\0') {
		const char *nl = strchr(line, '\n');
		const size_t line_len = (nl != NULL) ? (size_t)(nl - line) : strlen(line);
		if (line_len > pfx_len && strncmp(line, prefix, pfx_len) == 0) {
			const size_t id_len = line_len - pfx_len;
			if (id_len < out_sz) {
				memcpy(out_id, line + pfx_len, id_len);
				out_id[id_len] = '\0';
				return true;
			}
			return false;
		}
		if (nl == NULL)
			break;
		line = nl + 1;
	}

	return false;
}

static AngleLinkError run_adhoc_codesign(const char *path, const char *identifier) {
	char *const argv[] = {
		(char *)"codesign",
		(char *)"-f",
		(char *)"-s",
		(char *)"-",
		(char *)"-i",
		(char *)identifier,
		(char *)path,
		NULL
	};

	posix_spawn_file_actions_t actions;
	if (posix_spawn_file_actions_init(&actions) != 0)
		return ANGLE_LINK_ERR_CODESIGN;
	posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
	posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

	pid_t pid = 0;
	const int rc = posix_spawn(&pid, "/usr/bin/codesign", &actions, NULL, argv, environ);
	posix_spawn_file_actions_destroy(&actions);
	if (rc != 0)
		return ANGLE_LINK_ERR_CODESIGN;

	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
	}
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return ANGLE_LINK_ERR_CODESIGN;
	return ANGLE_LINK_OK;
}

static AngleLinkError write_and_replace_file(
	const char *binary_path,
	const uint8_t *buf,
	size_t len,
	mode_t mode,
	bool run_codesign,
	const char *codesign_identifier
) {
	char tmpl[PATH_MAX];
	const int n = snprintf(tmpl, sizeof(tmpl), "%s.amf.tmp.XXXXXX", binary_path);
	if (n <= 0 || (size_t)n >= sizeof(tmpl))
		return ANGLE_LINK_ERR_IO;

	int fd = mkstemp(tmpl);
	if (fd < 0)
		return ANGLE_LINK_ERR_IO;

	const bool wrote = write_all(fd, buf, len) && (fchmod(fd, mode) == 0);
	const int close_rc = close(fd);
	if (!wrote || close_rc != 0) {
		unlink(tmpl);
		return ANGLE_LINK_ERR_IO;
	}

	if (run_codesign) {
		char detected_id[256];
		const char *effective_id = codesign_identifier;
		if (effective_id == NULL || effective_id[0] == '\0') {
			if (detect_existing_codesign_id(binary_path, detected_id, sizeof(detected_id)))
				effective_id = detected_id;
			else
				effective_id = angle_path_basename(binary_path);
		}
		AngleLinkError cs_err = run_adhoc_codesign(tmpl, effective_id);
		if (cs_err != ANGLE_LINK_OK) {
			unlink(tmpl);
			return cs_err;
		}
	}

	if (rename(tmpl, binary_path) != 0) {
		unlink(tmpl);
		return ANGLE_LINK_ERR_IO;
	}

	return ANGLE_LINK_OK;
}

AngleLinkError angle_link_status_file(
	const char *binary_path,
	const char *dylib_path,
	AngleLinkStatus *out_status
) {
	if (binary_path == NULL || dylib_path == NULL || out_status == NULL)
		return ANGLE_LINK_ERR_INVALID_ARG;

	uint8_t *buf = NULL;
	size_t len = 0;
	AngleLinkError err = read_entire_file(binary_path, &buf, &len, NULL);
	if (err != ANGLE_LINK_OK)
		return err;

	err = angle_link_inspect_buffer(buf, len, dylib_path, out_status);
	free(buf);
	return err;
}

AngleLinkError angle_link_add_file(
	const char *binary_path,
	const char *dylib_path,
	bool run_codesign,
	const char *codesign_identifier
) {
	if (binary_path == NULL || dylib_path == NULL)
		return ANGLE_LINK_ERR_INVALID_ARG;

	uint8_t *buf = NULL;
	size_t len = 0;
	mode_t mode = 0755;
	AngleLinkError err = read_entire_file(binary_path, &buf, &len, &mode);
	if (err != ANGLE_LINK_OK)
		return err;

	err = angle_link_add_buffer(buf, len, dylib_path, kDefaultDylibVersion, kDefaultDylibVersion);
	if (err != ANGLE_LINK_OK) {
		free(buf);
		return err;
	}

	err = write_and_replace_file(binary_path, buf, len, mode, run_codesign, codesign_identifier);
	free(buf);
	return err;
}

AngleLinkError angle_link_remove_file(
	const char *binary_path,
	const char *dylib_path,
	bool run_codesign,
	const char *codesign_identifier
) {
	if (binary_path == NULL || dylib_path == NULL)
		return ANGLE_LINK_ERR_INVALID_ARG;

	uint8_t *buf = NULL;
	size_t len = 0;
	mode_t mode = 0755;
	AngleLinkError err = read_entire_file(binary_path, &buf, &len, &mode);
	if (err != ANGLE_LINK_OK)
		return err;

	err = angle_link_remove_buffer(buf, len, dylib_path);
	if (err != ANGLE_LINK_OK) {
		free(buf);
		return err;
	}

	err = write_and_replace_file(binary_path, buf, len, mode, run_codesign, codesign_identifier);
	free(buf);
	return err;
}
