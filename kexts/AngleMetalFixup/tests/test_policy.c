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

int main(void) {
	test_path_basename();
	test_smbios_gated_processes();
	test_metal_compat_processes();
	test_angle_caller_images();
	test_device_classification();
	test_milestones();
	puts("test_policy passed.");
	return 0;
}
