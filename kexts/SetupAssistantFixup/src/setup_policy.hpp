// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef SETUP_ASSISTANT_FIXUP_POLICY_HPP
#define SETUP_ASSISTANT_FIXUP_POLICY_HPP

#include <stddef.h>
#include <stdint.h>

namespace setupfixup {

constexpr const char *kSetupAssistantPath =
	"/System/Library/CoreServices/Setup Assistant.app/Contents/MacOS/Setup Assistant";
constexpr const char *kSetupAssistantBasename = "Setup Assistant";
constexpr const char *kTargetClassName = "MacBuddyWindowController";
constexpr const char *kSkipWelcomeSelector = "shouldSkipWelcomeToMac";
constexpr const char *kShowHelloSelector = "shouldShowHello";

constexpr size_t kPatchBytesLen = 6;

// x86_64: movl $1, %eax; retq
constexpr uint8_t kReturnTrueCode[kPatchBytesLen] = {
	0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3
};

// x86_64: xorl %eax, %eax; retq; nop; nop; nop
constexpr uint8_t kReturnFalseCode[kPatchBytesLen] = {
	0x31, 0xC0, 0xC3, 0x90, 0x90, 0x90
};

struct ReadCallbacks {
	bool (*read)(void *ctx, uint64_t offset, void *dst, size_t size);
	void *ctx;
	uint64_t fileSize;
};

struct PatchSite {
	bool valid;
	uint64_t fileOffset;
	uint8_t expected[kPatchBytesLen];
	uint8_t replacement[kPatchBytesLen];
	uint8_t length;
};

struct ResolvedPlan {
	uint64_t sliceOffset;
	uint64_t sliceSize;
	PatchSite skipWelcome;
	PatchSite showHello;
	uint32_t classCount;
	uint32_t methodCount;
	const char *error;
};

struct ApplyResult {
	size_t appliedCount;
	bool appliedWelcome;
	bool appliedHello;
	bool expectedMismatch;
};

bool isSetupAssistantPath(const char *path) noexcept;
bool isSetupAssistantBasename(const char *name) noexcept;
bool shouldPatchNow(int32_t metalAcceleratorCount, bool forcePatch) noexcept;
bool rangeOverlapsPlan(uint64_t rangeFileOffset, size_t rangeSize,
                       const ResolvedPlan &plan,
                       bool patchWelcome, bool patchHello) noexcept;

bool resolveSetupAssistantPlan(const ReadCallbacks &reader,
                               ResolvedPlan &outPlan,
                               bool patchWelcome = true,
                               bool patchHello = true) noexcept;

ApplyResult applyPatchesToRange(uint64_t rangeFileOffset,
                                uint8_t *buffer,
                                size_t bufferSize,
                                const ResolvedPlan &plan,
                                bool patchWelcome,
                                bool patchHello) noexcept;

} // namespace setupfixup

#endif // SETUP_ASSISTANT_FIXUP_POLICY_HPP
