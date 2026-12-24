// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "angle_metal_compat.h"
#include "angle_metal_link.h"

#include <mach-o/loader.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static void print_usage(FILE *out) {
	fprintf(
		out,
		"Usage:\n"
		"  angle-metal-link status [--dylib <path>] <driver-binary>\n"
		"  angle-metal-link add    [--dylib <path>] [--no-codesign] [--identifier <id>] <driver-binary>\n"
		"  angle-metal-link remove [--dylib <path>] [--no-codesign] [--identifier <id>] <driver-binary>\n"
		"\n"
		"Default dylib path:\n"
		"  %s\n",
		ANGLE_METAL_COMPAT_DEFAULT_INSTALL_PATH
	);
}

static const char *load_cmd_name(uint32_t cmd) {
	switch (cmd) {
		case LC_LOAD_DYLIB: return "LC_LOAD_DYLIB";
		case LC_LOAD_WEAK_DYLIB: return "LC_LOAD_WEAK_DYLIB";
		case LC_REEXPORT_DYLIB: return "LC_REEXPORT_DYLIB";
		case LC_LAZY_LOAD_DYLIB: return "LC_LAZY_LOAD_DYLIB";
		case LC_LOAD_UPWARD_DYLIB: return "LC_LOAD_UPWARD_DYLIB";
		default: return "NONE";
	}
}

int main(int argc, char **argv) {
	if (argc < 2) {
		print_usage(stderr);
		return 2;
	}

	const char *subcmd = argv[1];
	if (strcmp(subcmd, "-h") == 0 || strcmp(subcmd, "--help") == 0) {
		print_usage(stdout);
		return 0;
	}

	const bool is_status = strcmp(subcmd, "status") == 0;
	const bool is_add = strcmp(subcmd, "add") == 0;
	const bool is_remove = strcmp(subcmd, "remove") == 0;
	if (!is_status && !is_add && !is_remove) {
		fprintf(stderr, "angle-metal-link: unknown subcommand '%s'\n", subcmd);
		print_usage(stderr);
		return 2;
	}

	const char *dylib_path = ANGLE_METAL_COMPAT_DEFAULT_INSTALL_PATH;
	const char *identifier = NULL;
	bool run_codesign = true;
	const char *target = NULL;

	for (int i = 2; i < argc; ++i) {
		if (strcmp(argv[i], "--dylib") == 0) {
			if (i + 1 >= argc) {
				fprintf(stderr, "angle-metal-link: --dylib requires a path\n");
				return 2;
			}
			dylib_path = argv[++i];
		} else if (strcmp(argv[i], "--identifier") == 0) {
			if (i + 1 >= argc) {
				fprintf(stderr, "angle-metal-link: --identifier requires a value\n");
				return 2;
			}
			identifier = argv[++i];
		} else if (strcmp(argv[i], "--no-codesign") == 0) {
			run_codesign = false;
		} else if (argv[i][0] == '-') {
			fprintf(stderr, "angle-metal-link: unknown option '%s'\n", argv[i]);
			return 2;
		} else if (target == NULL) {
			target = argv[i];
		} else {
			fprintf(stderr, "angle-metal-link: unexpected argument '%s'\n", argv[i]);
			return 2;
		}
	}

	if (target == NULL) {
		fprintf(stderr, "angle-metal-link: missing <driver-binary> path\n");
		return 2;
	}

	if (is_status) {
		AngleLinkStatus st;
		const AngleLinkError err = angle_link_status_file(target, dylib_path, &st);
		if (err != ANGLE_LINK_OK) {
			fprintf(stderr, "angle-metal-link: %s: %s\n", target, angle_link_strerror(err));
			return 1;
		}
		printf("path=%s\n", target);
		printf("format=%s\n", st.is_fat ? "fat-x86_64" : "thin-x86_64");
		printf("filetype=%s\n", angle_link_filetype_name(st.filetype));
		printf("ncmds=%u\n", st.ncmds);
		printf("sizeofcmds=%u\n", st.sizeofcmds);
		printf("min_data_offset=0x%llx\n", (unsigned long long)st.min_data_offset);
		printf("header_slack=%llu\n", (unsigned long long)st.header_slack);
		printf("needed_cmdsize=%u\n", st.needed_cmdsize);
		printf("fits=%s\n", st.header_slack >= st.needed_cmdsize ? "yes" : "no");
		printf("dylib=%s\n", dylib_path);
		printf("linked=%s\n", st.dylib_linked ? "yes" : "no");
		printf("load_cmd=%s\n", load_cmd_name(st.linked_cmd));
		return 0;
	}

	if (is_add) {
		const AngleLinkError err = angle_link_add_file(target, dylib_path, run_codesign, identifier);
		if (err == ANGLE_LINK_ALREADY_PRESENT) {
			printf("already linked: %s -> %s\n", target, dylib_path);
			return 0;
		}
		if (err != ANGLE_LINK_OK) {
			fprintf(stderr, "angle-metal-link: add failed for %s: %s\n", target, angle_link_strerror(err));
			return 1;
		}
		printf("linked: %s -> %s (%s)\n", target, dylib_path, run_codesign ? "codesigned" : "unsigned");
		return 0;
	}

	const AngleLinkError err = angle_link_remove_file(target, dylib_path, run_codesign, identifier);
	if (err == ANGLE_LINK_NOT_FOUND) {
		printf("not linked: %s\n", target);
		return 0;
	}
	if (err != ANGLE_LINK_OK) {
		fprintf(stderr, "angle-metal-link: remove failed for %s: %s\n", target, angle_link_strerror(err));
		return 1;
	}
	printf("unlinked: %s (%s)\n", target, run_codesign ? "codesigned" : "unsigned");
	return 0;
}
