// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "resource_policy.hpp"

#include <cstdio>
#include <cstring>
#include <string>

namespace {

int gFailures = 0;

void expect(bool cond, const char *desc) {
	if (!cond) {
		std::fprintf(stderr, "FAIL: %s\n", desc);
		++gFailures;
	}
}

void testBundleId() {
	expect(hda_resource::isAppleHDABundleId("com.apple.driver.AppleHDA"), "exact AppleHDA bundle id");
	expect(!hda_resource::isAppleHDABundleId(nullptr), "null bundle id");
	expect(!hda_resource::isAppleHDABundleId(""), "empty bundle id");
	expect(!hda_resource::isAppleHDABundleId("com.apple.driver.AppleHDA2"), "prefix mismatch");
	expect(!hda_resource::isAppleHDABundleId("com.apple.driver.AppleGFXHDA"), "other audio kext");
}

void testResourceNames() {
	expect(hda_resource::isValidResourceName("Platforms.xml.zlib"), "Platforms.xml.zlib valid");
	expect(hda_resource::isValidResourceName("layout1.xml.zlib"), "layout1.xml.zlib valid");
	expect(hda_resource::isValidResourceName("layout128.xml.zlib"), "layout128.xml.zlib valid");
	expect(hda_resource::isValidResourceName("layout_custom-2.xml.zlib"), "underscore/hyphen valid");

	expect(!hda_resource::isValidResourceName(nullptr), "null name rejected");
	expect(!hda_resource::isValidResourceName(""), "empty name rejected");
	expect(!hda_resource::isValidResourceName(".xml.zlib"), "bare suffix rejected");
	expect(!hda_resource::isValidResourceName(".hidden.xml.zlib"), "leading dot rejected");
	expect(!hda_resource::isValidResourceName("../Platforms.xml.zlib"), "parent traversal rejected");
	expect(!hda_resource::isValidResourceName("a/b.xml.zlib"), "slash rejected");
	expect(!hda_resource::isValidResourceName("a\\b.xml.zlib"), "backslash rejected");
	expect(!hda_resource::isValidResourceName("foo..bar.xml.zlib"), "double dot rejected");
	expect(!hda_resource::isValidResourceName("Platforms.xml"), "missing .zlib suffix rejected");
	expect(!hda_resource::isValidResourceName("Info.plist"), "plist rejected");
	expect(!hda_resource::isValidResourceName("Platforms.xml.zlib "), "trailing space rejected");
	expect(!hda_resource::isValidResourceName("Platforms.xml.zlib\n"), "control char rejected");

	std::string maxValid(hda_resource::kMaxResourceNameLen - 9U, 'a');
	maxValid += ".xml.zlib";
	expect(hda_resource::isValidResourceName(maxValid.c_str()), "exact max length name valid");

	std::string tooLong(hda_resource::kMaxResourceNameLen - 8U, 'a');
	tooLong += ".xml.zlib";
	expect(!hda_resource::isValidResourceName(tooLong.c_str()), "oversized name rejected");
}

void testBuildPath() {
	char path[hda_resource::kMaxPathLen];
	expect(hda_resource::buildResourcePath("Platforms.xml.zlib", path, sizeof(path)), "build Platforms path");
	expect(
		std::strcmp(path, "/System/Library/Extensions/AppleHDA.kext/Contents/Resources/Platforms.xml.zlib") == 0,
		"Platforms path exact match");

	expect(hda_resource::buildResourcePath("layout128.xml.zlib", path, sizeof(path)), "build layout128 path");
	expect(
		std::strcmp(path, "/System/Library/Extensions/AppleHDA.kext/Contents/Resources/layout128.xml.zlib") == 0,
		"layout128 path exact match");

	expect(!hda_resource::buildResourcePath("../etc/passwd.xml.zlib", path, sizeof(path)), "reject traversal in buildResourcePath");
	expect(!hda_resource::buildResourcePath("Platforms.xml.zlib", nullptr, sizeof(path)), "reject null output buffer");
	expect(!hda_resource::buildResourcePath("Platforms.xml.zlib", path, 0), "reject zero output buffer");
	expect(!hda_resource::buildResourcePath("Platforms.xml.zlib", path, 78), "reject buffer 1 byte too short");
	expect(hda_resource::buildResourcePath("Platforms.xml.zlib", path, 79), "accept exact-fit buffer");
}

void testTags() {
	expect(!hda_resource::isLocalResourceTag(0x4843FFFFU), "below tag range");
	expect(hda_resource::isLocalResourceTag(0x48440000U), "tag range start");
	expect(hda_resource::isLocalResourceTag(0x4844FFFFU), "tag range end");
	expect(!hda_resource::isLocalResourceTag(0x48450000U), "above tag range");
	expect(!hda_resource::isLocalResourceTag(0xFFFFFFFFU), "invalid tag not local");

	expect(hda_resource::nextTag(0x48440000U) == 0x48440001U, "tag increments");
	expect(hda_resource::nextTag(0x4844FFFFU) == 0x48440000U, "tag wraps at end");
	expect(hda_resource::nextTag(0U) == 0x48440000U, "out-of-range tag resets to base");
}

} // namespace

int main() {
	testBundleId();
	testResourceNames();
	testBuildPath();
	testTags();

	if (gFailures != 0) {
		std::fprintf(stderr, "%d test(s) failed\n", gFailures);
		return 1;
	}
	std::printf("AppleHDAResourceProvider policy tests passed.\n");
	return 0;
}
