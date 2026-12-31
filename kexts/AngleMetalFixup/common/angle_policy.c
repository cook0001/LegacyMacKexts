// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "angle_policy.h"

const char kAngleDisabledFeaturesDefault[] =
	"disableMetalOnNvidia:"
	"hasTextureSwizzle:"
	"hasDepthAutoResolve:"
	"hasStencilAutoResolve:"
	"allowRenderpassWithoutAttachment";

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

bool angle_is_t2_model(const char *model) {
	if (model == NULL || model[0] == '\0')
		return false;

	static const char *const kT2Models[] = {
		"MacBookAir8,1",
		"MacBookAir8,2",
		"MacBookAir9,1",
		"MacBookPro15,1",
		"MacBookPro15,2",
		"MacBookPro15,3",
		"MacBookPro15,4",
		"MacBookPro16,1",
		"MacBookPro16,2",
		"MacBookPro16,3",
		"MacBookPro16,4",
		"MacPro7,1",
		"Macmini8,1",
		"iMac20,1",
		"iMac20,2",
		"iMacPro1,1",
	};
	return matches_any_exact(model, kT2Models, sizeof(kT2Models) / sizeof(kT2Models[0]));
}

bool angle_is_t2_board_id(const char *board_id) {
	if (board_id == NULL || board_id[0] == '\0')
		return false;

	static const char *const kT2BoardIds[] = {
		"Mac-827FAC58A8FDFA22", // MacBookAir8,1
		"Mac-226CB3C6A851A671", // MacBookAir8,2
		"Mac-0CFF9C7C2B63DF8D", // MacBookAir9,1
		"Mac-937A206F2EE63C01", // MacBookPro15,1
		"Mac-827FB448E656EC26", // MacBookPro15,2
		"Mac-1E7E29AD0135F9BC", // MacBookPro15,3
		"Mac-53FDB3D8DB8CA971", // MacBookPro15,4
		"Mac-E1008331FDC96864", // MacBookPro16,1
		"Mac-5F9802EFE386AA28", // MacBookPro16,2
		"Mac-E7203C0F68AA0004", // MacBookPro16,3
		"Mac-A61BADE1FDAD7B05", // MacBookPro16,4
		"Mac-27AD2F918AE68F61", // MacPro7,1
		"Mac-7BA5B2DFE22DDD8C", // Macmini8,1
		"Mac-CFF7D910A743CAAF", // iMac20,1
		"Mac-AF89B6D9451A490B", // iMac20,2
		"Mac-7BA5B2D9E42DDD94", // iMacPro1,1
	};
	return matches_any_exact(board_id, kT2BoardIds, sizeof(kT2BoardIds) / sizeof(kT2BoardIds[0]));
}

static bool is_ascii_alpha(char c) {
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static bool parse_u32_digits(const char **cursor, uint32_t *out) {
	const char *p = *cursor;
	if (*p < '0' || *p > '9')
		return false;
	uint32_t val = 0;
	while (*p >= '0' && *p <= '9') {
		uint32_t digit = (uint32_t)(*p - '0');
		if (val > 9999U)
			return false;
		val = val * 10U + digit;
		++p;
	}
	*cursor = p;
	*out = val;
	return true;
}

bool angle_is_smbios_blacklisted(const char *model) {
	if (model == NULL || model[0] == '\0')
		return false;
	if (angle_is_t2_model(model))
		return false;

	const char *p = model;
	char prefix[16];
	size_t plen = 0;
	while (is_ascii_alpha(*p)) {
		if (plen + 1 >= sizeof(prefix))
			return false;
		prefix[plen++] = *p++;
	}
	prefix[plen] = '\0';
	if (plen == 0)
		return false;

	uint32_t major = 0;
	uint32_t minor = 0;
	if (!parse_u32_digits(&p, &major))
		return false;
	if (*p != ',')
		return false;
	++p;
	if (!parse_u32_digits(&p, &minor))
		return false;
	if (*p != '\0')
		return false;

	typedef struct {
		const char *family;
		uint32_t min_major;
		uint32_t min_minor;
	} AngleMinModel;

	static const AngleMinModel kMinModels[] = {
		{ "MacBookAir", 8U,  1U },
		{ "MacBookPro", 13U, 1U },
		{ "MacBook",    9U,  1U },
		{ "Macmini",    8U,  1U },
		{ "iMac",       17U, 1U },
		{ "iMacPro",    1U,  1U },
	};

	for (size_t i = 0; i < sizeof(kMinModels) / sizeof(kMinModels[0]); ++i) {
		if (cstr_eq(prefix, kMinModels[i].family)) {
			return (major < kMinModels[i].min_major) ||
			       (major == kMinModels[i].min_major && minor < kMinModels[i].min_minor);
		}
	}
	return false;
}

const char *angle_select_dt_or_lilu_string(const char *dt_val, const char *lilu_val) {
	if (dt_val != NULL && dt_val[0] != '\0')
		return dt_val;
	if (lilu_val != NULL && lilu_val[0] != '\0')
		return lilu_val;
	return "";
}

bool angle_should_activate_kernel_hook(const char *model,
                                       const char *board_id,
                                       bool has_bridge_model) {
	if (has_bridge_model)
		return false;
	if (angle_is_t2_model(model))
		return false;
	if (angle_is_t2_board_id(board_id))
		return false;
	return angle_is_smbios_blacklisted(model);
}
