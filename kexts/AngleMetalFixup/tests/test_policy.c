// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "angle_policy.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void test_path_basename(void) {
	assert(strcmp(angle_path_basename(NULL), "") == 0);
	assert(strcmp(angle_path_basename(""), "") == 0);
	assert(strcmp(angle_path_basename("Google Chrome Framework"), "Google Chrome Framework") == 0);
	assert(strcmp(angle_path_basename("/a/b/c/libANGLE-shared.dylib"), "libANGLE-shared.dylib") == 0);
	assert(strcmp(angle_path_basename("/WebCore"), "WebCore") == 0);
	assert(strcmp(angle_path_basename("/"), "/") == 0);
}

static void test_smbios_gated_processes(void) {
	const char *should_match[] = {
		"Google Chrome",
		"Google Chrome Canary",
		"Google Chrome Helper",
		"Google Chrome Helper (GPU)",
		"Google Chrome Helper (Renderer)",
		"Brave Browser",
		"Brave Browser Helper (GPU)",
		"Microsoft Edge",
		"Vivaldi",
		"Arc",
		"Opera",
		"Chromium",
		"Thorium",
		"Helium",
		"Orion",
		"Electron Helper (GPU)",
		"Code Helper (GPU)",
		"Safari",
		"Safari Technology Preview",
		"com.apple.WebKit.GPU",
		"com.apple.WebKit.WebContent",
		"com.apple.WebKit.GPU.Development",
		"firefox",
		"firefox-bin",
		"zen",
		"zen-bin",
		"plugin-container",
		"thunderbird",
		"waterfox",
		"librewolf",
		"floorp",
		"mullvadbrowser",
		"torbrowser",
		"QtWebEngineProcess",
	};
	for (size_t i = 0; i < sizeof(should_match) / sizeof(should_match[0]); ++i) {
		assert(angle_is_smbios_gated_process(should_match[i]));
	}

	const char *should_not_match[] = {
		NULL,
		"",
		" Helper",
		" Helper (GPU)",
		"WindowServer",
		"Finder",
		"loginwindow",
		"MTLCompilerService",
		"zenity",
		"zend",
		"MyHelper",
		"App Helperish",
		"App Helper GPU",
		"kernel_task",
		"launchd",
	};
	for (size_t i = 0; i < sizeof(should_not_match) / sizeof(should_not_match[0]); ++i) {
		assert(!angle_is_smbios_gated_process(should_not_match[i]));
	}
}

static void test_metal_compat_processes(void) {
	const char *should_match[] = {
		"Google Chrome Helper",
		"Google Chrome Helper (GPU)",
		"Brave Browser Helper (GPU)",
		"Electron Helper (GPU)",
		"com.apple.WebKit.GPU",
		"com.apple.WebKit.WebContent",
		"firefox",
		"firefox-bin",
		"zen",
		"zen-bin",
		"plugin-container",
		"thunderbird",
		"thunderbird-bin",
		"waterfox",
		"librewolf",
		"floorp",
		"mullvadbrowser",
		"torbrowser",
		"QtWebEngineProcess",
	};
	for (size_t i = 0; i < sizeof(should_match) / sizeof(should_match[0]); ++i) {
		assert(angle_is_metal_compat_process(should_match[i]));
	}

	// Main AppKit browser UI processes and system daemons must stay untouched.
	const char *should_not_match[] = {
		NULL,
		"",
		" Helper",
		"WindowServer",
		"Safari",
		"Safari Technology Preview",
		"Google Chrome",
		"Brave Browser",
		"Microsoft Edge",
		"Arc",
		"Finder",
		"MTLCompilerService",
		"zenity",
		"firefoxish",
		"plugin-container-extra",
	};
	for (size_t i = 0; i < sizeof(should_not_match) / sizeof(should_not_match[0]); ++i) {
		assert(!angle_is_metal_compat_process(should_not_match[i]));
	}
}

static void test_angle_caller_images(void) {
	const char *allowed[] = {
		"/Applications/Google Chrome.app/Contents/Frameworks/Google Chrome Framework.framework/Versions/159.0/Google Chrome Framework",
		"/Applications/Brave Browser.app/Contents/Frameworks/Brave Browser Framework.framework/Brave Browser Framework",
		"/Applications/Visual Studio Code.app/Contents/Frameworks/Electron Framework.framework/Electron Framework",
		"/System/Library/Frameworks/WebKit.framework/Versions/A/Frameworks/WebCore.framework/Versions/A/Frameworks/libANGLE-shared.dylib",
		"/System/Library/Frameworks/WebKit.framework/Versions/A/Frameworks/WebCore.framework/Versions/A/WebCore",
		"/opt/browser/libGLESv2.dylib",
		"/opt/browser/libEGL.dylib",
		"/opt/qt/QtWebEngineCore.framework/Versions/A/QtWebEngineCore",
		"Chromium Framework",
	};
	for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i) {
		assert(angle_is_angle_caller_image(allowed[i]));
	}

	const char *denied[] = {
		NULL,
		"",
		" Framework",
		"/Applications/Firefox.app/Contents/MacOS/XUL",
		"/System/Library/Frameworks/WebGPU.framework/Versions/A/WebGPU",
		"/System/Library/Frameworks/Metal.framework/Versions/A/Metal",
		"/System/Library/Frameworks/CoreImage.framework/Versions/A/CoreImage",
		"/System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore",
		"/System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/SkyLight",
		"/System/Library/Extensions/AppleIntelHD4000GraphicsMTLDriver.bundle/Contents/MacOS/AppleIntelHD4000GraphicsMTLDriver",
		"/System/Library/Extensions/GeForceMTLDriver.bundle/Contents/MacOS/GeForceMTLDriver",
		"libANGLE-shared.dylib.bak",
	};
	for (size_t i = 0; i < sizeof(denied) / sizeof(denied[0]); ++i) {
		assert(!angle_is_angle_caller_image(denied[i]));
	}
}

static void test_device_classification(void) {
	assert(angle_classify_device_class("MTLIGAccelDevice") == ANGLE_DEVICE_INTEL_MAC1);
	assert(angle_classify_device_class("AppleIntelHD4000MTLDevice") == ANGLE_DEVICE_INTEL_MAC1);
	assert(angle_classify_device_class("NVMTLDevice") == ANGLE_DEVICE_KEPLER);
	assert(angle_classify_device_class("GeForceMTLDevice") == ANGLE_DEVICE_KEPLER);

	assert(angle_classify_device_class("AMDMTLBronzeDevice") == ANGLE_DEVICE_OTHER);
	assert(angle_classify_device_class("AMDRadeonX4000_AMDGFX7MTLDevice") == ANGLE_DEVICE_OTHER);
	assert(angle_classify_device_class("AGXG15XDevice") == ANGLE_DEVICE_OTHER);
	assert(angle_classify_device_class("_MTLDevice") == ANGLE_DEVICE_OTHER);
	assert(angle_classify_device_class("") == ANGLE_DEVICE_OTHER);
	assert(angle_classify_device_class(NULL) == ANGLE_DEVICE_OTHER);
}

static void test_milestones(void) {
	assert(!angle_should_log_milestone(0));
	for (uint64_t i = 1; i <= 10; ++i)
		assert(angle_should_log_milestone(i));
	assert(!angle_should_log_milestone(11));
	assert(!angle_should_log_milestone(99));
	assert(angle_should_log_milestone(100));
	assert(!angle_should_log_milestone(101));
	assert(angle_should_log_milestone(1000));
	assert(angle_should_log_milestone(10000));
	assert(!angle_should_log_milestone(UINT64_MAX));
}

static void test_t2_and_smbios_kernel_gate(void) {
	const char *t2_models[] = {
		"MacBookAir8,1", "MacBookAir8,2", "MacBookAir9,1",
		"MacBookPro15,1", "MacBookPro15,2", "MacBookPro15,3", "MacBookPro15,4",
		"MacBookPro16,1", "MacBookPro16,2", "MacBookPro16,3", "MacBookPro16,4",
		"MacPro7,1", "Macmini8,1", "iMac20,1", "iMac20,2", "iMacPro1,1",
	};
	const char *t2_boards[] = {
		"Mac-827FAC58A8FDFA22", "Mac-226CB3C6A851A671", "Mac-0CFF9C7C2B63DF8D",
		"Mac-937A206F2EE63C01", "Mac-827FB448E656EC26", "Mac-1E7E29AD0135F9BC",
		"Mac-53FDB3D8DB8CA971", "Mac-E1008331FDC96864", "Mac-5F9802EFE386AA28",
		"Mac-E7203C0F68AA0004", "Mac-A61BADE1FDAD7B05", "Mac-27AD2F918AE68F61",
		"Mac-7BA5B2DFE22DDD8C", "Mac-CFF7D910A743CAAF", "Mac-AF89B6D9451A490B",
		"Mac-7BA5B2D9E42DDD94",
	};

	for (size_t i = 0; i < sizeof(t2_models) / sizeof(t2_models[0]); ++i) {
		assert(angle_is_t2_model(t2_models[i]));
		assert(!angle_is_smbios_blacklisted(t2_models[i]));
		assert(!angle_should_activate_kernel_hook(t2_models[i], "Mac-2BD1B31983FE1663", false));
	}
	for (size_t i = 0; i < sizeof(t2_boards) / sizeof(t2_boards[0]); ++i) {
		assert(angle_is_t2_board_id(t2_boards[i]));
		// Even with a spoofed pre-2016 SMBIOS model, a T2 board-id must refuse activation.
		assert(!angle_should_activate_kernel_hook("MacBookPro11,3", t2_boards[i], false));
	}

	// Physical bridge-model property must refuse activation even if both model and board-id are spoofed.
	assert(!angle_should_activate_kernel_hook("MacBookPro11,3", "Mac-2BD1B31983FE1663", true));

	// Pre-2016 non-T2 Macs below ANGLE's cutoff must activate.
	const char *blacklisted[] = {
		"MacBookAir5,2", "MacBookAir6,2", "MacBookAir7,2",
		"MacBookPro9,2", "MacBookPro10,1", "MacBookPro11,3", "MacBookPro12,1",
		"MacBook8,1",
		"Macmini6,2", "Macmini7,1",
		"iMac13,2", "iMac14,2", "iMac15,1", "iMac16,2",
	};
	for (size_t i = 0; i < sizeof(blacklisted) / sizeof(blacklisted[0]); ++i) {
		assert(!angle_is_t2_model(blacklisted[i]));
		assert(angle_is_smbios_blacklisted(blacklisted[i]));
		assert(angle_should_activate_kernel_hook(blacklisted[i], "Mac-2BD1B31983FE1663", false));
	}

	// 2016+ models, MacPro, and malformed/NULL inputs must fail closed.
	const char *not_blacklisted[] = {
		NULL, "", "MacBookPro", "MacBookPro11", "MacBookPro11,", "MacBookPro,3",
		"MacBookPro11,3x", "MacBookPro99999999,1", "VeryLongModelPrefixName1,1",
		"MacBookAir8,1", "MacBookPro13,1", "MacBookPro14,3", "MacBook9,1",
		"Macmini8,1", "iMac17,1", "iMac19,1", "iMacPro1,1",
		"MacPro5,1", "MacPro6,1", "MacPro7,1",
	};
	for (size_t i = 0; i < sizeof(not_blacklisted) / sizeof(not_blacklisted[0]); ++i) {
		assert(!angle_is_smbios_blacklisted(not_blacklisted[i]));
		assert(!angle_should_activate_kernel_hook(not_blacklisted[i], "Mac-2BD1B31983FE1663", false));
	}

	assert(!angle_is_t2_model(NULL));
	assert(!angle_is_t2_model(""));
	assert(!angle_is_t2_board_id(NULL));
	assert(!angle_is_t2_board_id(""));

	// Prefer clean IODeviceTree strings over Lilu BaseDeviceInfo strings that may carry
	// trailing bytes from Lilu's UTF-16LE /efi/platform Model over-read bug.
	assert(strcmp(angle_select_dt_or_lilu_string("MacBookPro11,3", "MacBookPro11,3DvcPtsupre"), "MacBookPro11,3") == 0);
	assert(strcmp(angle_select_dt_or_lilu_string("MacBookPro11,3", NULL), "MacBookPro11,3") == 0);
	assert(strcmp(angle_select_dt_or_lilu_string("MacBookPro11,3", ""), "MacBookPro11,3") == 0);
	assert(strcmp(angle_select_dt_or_lilu_string("", "MacBookPro11,3"), "MacBookPro11,3") == 0);
	assert(strcmp(angle_select_dt_or_lilu_string(NULL, "MacBookPro11,3"), "MacBookPro11,3") == 0);
	assert(strcmp(angle_select_dt_or_lilu_string(NULL, NULL), "") == 0);
	assert(strcmp(angle_select_dt_or_lilu_string("", ""), "") == 0);
}

int main(void) {
	test_path_basename();
	test_smbios_gated_processes();
	test_metal_compat_processes();
	test_angle_caller_images();
	test_device_classification();
	test_milestones();
	test_t2_and_smbios_kernel_gate();
	puts("test_policy passed.");
	return 0;
}
