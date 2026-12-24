// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "resource_policy.hpp"

namespace hda_resource {

namespace {

inline constexpr const char kRequiredSuffix[] = ".xml.zlib";
inline constexpr size_t kRequiredSuffixLen = sizeof(kRequiredSuffix) - 1U;
inline constexpr size_t kResourceBaseDirLen = sizeof(kResourceBaseDir) - 1U;

size_t boundedStrlen(const char *s, size_t maxLen) {
	size_t n = 0;
	while (n < maxLen && s[n] != '\0') {
		++n;
	}
	return n;
}

bool isSafeNameChar(char c) {
	return (c >= 'A' && c <= 'Z') ||
		(c >= 'a' && c <= 'z') ||
		(c >= '0' && c <= '9') ||
		c == '.' || c == '_' || c == '-';
}

} // namespace

bool isAppleHDABundleId(const char *kextIdentifier) {
	if (kextIdentifier == nullptr) {
		return false;
	}
	for (size_t i = 0; ; ++i) {
		if (kextIdentifier[i] != kAppleHDABundleId[i]) {
			return false;
		}
		if (kAppleHDABundleId[i] == '\0') {
			return true;
		}
	}
}

bool isValidResourceName(const char *resourceName) {
	if (resourceName == nullptr) {
		return false;
	}

	const size_t len = boundedStrlen(resourceName, kMaxResourceNameLen + 1U);
	if (len <= kRequiredSuffixLen || len > kMaxResourceNameLen) {
		return false;
	}
	if (resourceName[0] == '.') {
		return false;
	}

	for (size_t i = 0; i < len; ++i) {
		const char c = resourceName[i];
		if (!isSafeNameChar(c)) {
			return false;
		}
		if (c == '.' && i + 1U < len && resourceName[i + 1U] == '.') {
			return false;
		}
	}

	const size_t suffixStart = len - kRequiredSuffixLen;
	for (size_t i = 0; i < kRequiredSuffixLen; ++i) {
		if (resourceName[suffixStart + i] != kRequiredSuffix[i]) {
			return false;
		}
	}
	return true;
}

bool buildResourcePath(const char *resourceName, char *outPath, size_t outPathSize) {
	if (outPath == nullptr || outPathSize == 0U || !isValidResourceName(resourceName)) {
		return false;
	}

	const size_t nameLen = boundedStrlen(resourceName, kMaxResourceNameLen + 1U);
	const size_t totalLen = kResourceBaseDirLen + 1U + nameLen;
	if (totalLen + 1U > outPathSize) {
		return false;
	}

	size_t pos = 0;
	for (size_t i = 0; i < kResourceBaseDirLen; ++i) {
		outPath[pos++] = kResourceBaseDir[i];
	}
	outPath[pos++] = '/';
	for (size_t i = 0; i < nameLen; ++i) {
		outPath[pos++] = resourceName[i];
	}
	outPath[pos] = '\0';
	return true;
}

bool isLocalResourceTag(uint32_t tag) {
	return tag >= kTagBase && tag < kTagEnd;
}

uint32_t nextTag(uint32_t current) {
	if (current < kTagBase || current >= kTagEnd - 1U) {
		return kTagBase;
	}
	return current + 1U;
}

} // namespace hda_resource
