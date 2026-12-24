// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "angle_policy.h"

const char kAngleDisabledFeaturesDefault[] =
	"disableMetalOnNvidia:"
	"hasTextureSwizzle:"
	"hasDepthAutoResolve:"
	"hasStencilAutoResolve:"
	"allowRenderpassWithoutAttachment";

const char kAngleEnabledFeaturesDefault[] = "hasEvents";

static size_t cstr_len(const char *s) {
	size_t n = 0;
	while (s[n] != '\0')
		++n;
	return n;
}

static bool cstr_eq(const char *a, const char *b) {
	while (*a != '\0' && *a == *b) {
		++a;
		++b;
	}
	return *a == *b;
}

static bool cstr_starts_with(const char *s, const char *prefix) {
	while (*prefix != '\0') {
		if (*s != *prefix)
			return false;
		++s;
		++prefix;
	}
	return true;
}

static bool cstr_ends_with_after_prefix(const char *s, const char *suffix) {
	const size_t slen = cstr_len(s);
	const size_t suflen = cstr_len(suffix);
	if (slen <= suflen)
		return false;
	return cstr_eq(s + (slen - suflen), suffix);
}

static bool is_helper_process(const char *name) {
	// Require a non-empty host app name before " Helper".
	for (size_t i = 1; name[i] != '\0'; ++i) {
		if (cstr_starts_with(name + i, " Helper")) {
			const char tail = name[i + 7];
			if (tail == '\0' || (tail == ' ' && name[i + 8] == '('))
				return true;
		}
	}
	return false;
}

static bool matches_any_prefix(const char *s, const char *const *table, size_t count) {
	for (size_t i = 0; i < count; ++i) {
		if (cstr_starts_with(s, table[i]))
			return true;
	}
	return false;
}

static bool matches_any_exact(const char *s, const char *const *table, size_t count) {
	for (size_t i = 0; i < count; ++i) {
		if (cstr_eq(s, table[i]))
			return true;
	}
	return false;
}

static bool matches_exact_or_dash_variant(const char *s, const char *base) {
	const size_t blen = cstr_len(base);
	if (!cstr_starts_with(s, base))
		return false;
	return s[blen] == '\0' || s[blen] == '-';
}

const char *angle_path_basename(const char *path) {
	if (path == NULL)
		return "";
	const char *base = path;
	for (const char *p = path; *p != '\0'; ++p) {
		if (*p == '/' && p[1] != '\0')
			base = p + 1;
	}
	return base;
}

bool angle_is_smbios_gated_process(const char *proc_name) {
	if (proc_name == NULL || proc_name[0] == '\0')
		return false;

	if (is_helper_process(proc_name))
		return true;

	static const char *const kPrefixes[] = {
		"com.apple.WebKit.",
		"Google Chrome",
		"Safari",
		"firefox",
		"zen-bin",
	};
	if (matches_any_prefix(proc_name, kPrefixes, sizeof(kPrefixes) / sizeof(kPrefixes[0])))
		return true;

	static const char *const kExact[] = {
		"zen",
		"plugin-container",
		"thunderbird",
		"waterfox",
		"librewolf",
		"floorp",
		"mullvadbrowser",
		"torbrowser",
		"QtWebEngineProcess",
		"Chromium",
		"Brave Browser",
		"Microsoft Edge",
		"Vivaldi",
		"Arc",
		"Opera",
		"Thorium",
		"Helium",
		"Orion",
	};
	return matches_any_exact(proc_name, kExact, sizeof(kExact) / sizeof(kExact[0]));
}

bool angle_is_metal_compat_process(const char *proc_name) {
	if (proc_name == NULL || proc_name[0] == '\0')
		return false;

	if (is_helper_process(proc_name))
		return true;

	if (cstr_starts_with(proc_name, "com.apple.WebKit."))
		return true;

	static const char *const kExact[] = {
		"zen",
		"plugin-container",
		"QtWebEngineProcess",
	};
	if (matches_any_exact(proc_name, kExact, sizeof(kExact) / sizeof(kExact[0])))
		return true;

	static const char *const kGeckoBinaries[] = {
		"firefox",
		"zen-bin",
		"thunderbird",
		"waterfox",
		"librewolf",
		"floorp",
		"mullvadbrowser",
		"torbrowser",
	};
	for (size_t i = 0; i < sizeof(kGeckoBinaries) / sizeof(kGeckoBinaries[0]); ++i) {
		if (matches_exact_or_dash_variant(proc_name, kGeckoBinaries[i]))
			return true;
	}

	return false;
}

bool angle_is_angle_caller_image(const char *image_path) {
	if (image_path == NULL || image_path[0] == '\0')
		return false;

	const char *base = angle_path_basename(image_path);
	if (base[0] == '\0')
		return false;

	if (cstr_ends_with_after_prefix(base, " Framework"))
		return true;

	static const char *const kExactImages[] = {
		"libANGLE-shared.dylib",
		"libGLESv2.dylib",
		"libEGL.dylib",
		"WebCore",
		"QtWebEngineCore",
	};
	return matches_any_exact(base, kExactImages, sizeof(kExactImages) / sizeof(kExactImages[0]));
}

AngleDeviceKind angle_classify_device_class(const char *objc_class_name) {
	if (objc_class_name == NULL || objc_class_name[0] == '\0')
		return ANGLE_DEVICE_OTHER;

	if (cstr_starts_with(objc_class_name, "NVMTL") ||
	    cstr_starts_with(objc_class_name, "GeForce")) {
		return ANGLE_DEVICE_KEPLER;
	}

	if (cstr_starts_with(objc_class_name, "MTLIG") ||
	    cstr_starts_with(objc_class_name, "AppleIntel")) {
		return ANGLE_DEVICE_INTEL_MAC1;
	}

	return ANGLE_DEVICE_OTHER;
}

bool angle_should_log_milestone(uint64_t count) {
	if (count == 0)
		return false;
	if (count <= 10)
		return true;
	uint64_t power = 100;
	while (power <= count) {
		if (count == power)
			return true;
		if (power > UINT64_MAX / 10)
			break;
		power *= 10;
	}
	return false;
}
