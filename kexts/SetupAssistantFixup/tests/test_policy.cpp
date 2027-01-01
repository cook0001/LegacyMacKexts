// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "setup_policy.hpp"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>

namespace {

struct BufferReaderCtx {
	const uint8_t *data;
	size_t size;
};

bool readFromBuffer(void *rawCtx, uint64_t offset, void *dst, size_t size) noexcept {
	const auto *ctx = static_cast<const BufferReaderCtx *>(rawCtx);
	if (ctx == nullptr || dst == nullptr)
		return false;
	if (offset > ctx->size || size > ctx->size - offset)
		return false;
	memcpy(dst, ctx->data + offset, size);
	return true;
}

void putLE16(std::vector<uint8_t> &buf, size_t off, uint16_t v) {
	buf[off] = static_cast<uint8_t>(v & 0xFFU);
	buf[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
}

void putLE32(std::vector<uint8_t> &buf, size_t off, uint32_t v) {
	for (size_t i = 0; i < 4; ++i)
		buf[off + i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFU);
}

void putLE64(std::vector<uint8_t> &buf, size_t off, uint64_t v) {
	for (size_t i = 0; i < 8; ++i)
		buf[off + i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFU);
}

void putBE32(std::vector<uint8_t> &buf, size_t off, uint32_t v) {
	buf[off] = static_cast<uint8_t>((v >> 24) & 0xFFU);
	buf[off + 1] = static_cast<uint8_t>((v >> 16) & 0xFFU);
	buf[off + 2] = static_cast<uint8_t>((v >> 8) & 0xFFU);
	buf[off + 3] = static_cast<uint8_t>(v & 0xFFU);
}

void putBE64(std::vector<uint8_t> &buf, size_t off, uint64_t v) {
	putBE32(buf, off, static_cast<uint32_t>(v >> 32));
	putBE32(buf, off + 4, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
}

void putStr16(std::vector<uint8_t> &buf, size_t off, const char *s) {
	const size_t n = strlen(s);
	assert(n <= 16);
	memcpy(buf.data() + off, s, n);
}

enum class PointerMode {
	Plain,
	ChainedOffset,
	ChainedAbsolute,
};

enum class MethodListMode {
	Classic24,
	RelativeDirect,
	RelativeSelRef,
};

struct FixtureOptions {
	PointerMode ptrMode;
	MethodListMode mlMode;
	uint32_t welcomeCodeOff;
	uint32_t helloCodeOff;
	bool includeHello;
	bool includeClass;
};

constexpr uint64_t kBaseVm = 0x100000000ULL;
constexpr uint8_t kWelcomeOrig[6] = { 0x55, 0x48, 0x89, 0xE5, 0x41, 0x57 };
constexpr uint8_t kHelloOrig[6] = { 0x55, 0x48, 0x89, 0xE5, 0x41, 0x56 };

uint64_t encodePtr(uint64_t va, PointerMode mode, uint64_t nextStride = 2) {
	if (mode == PointerMode::Plain)
		return va;
	if (mode == PointerMode::ChainedOffset) {
		const uint64_t rel = va - kBaseVm;
		return (nextStride << 51) | (rel & 0xFFFFFFFFFULL);
	}
	return (nextStride << 51) | (va & 0xFFFFFFFFFULL);
}

// Build a minimal, valid 64-bit x86_64 Mach-O image with __TEXT, __DATA_CONST, __DATA,
// and optional LC_DYLD_CHAINED_FIXUPS.
std::vector<uint8_t> buildSyntheticMachO(const FixtureOptions &opt) {
	// Layout:
	//   0x0000..0x3FFF : __TEXT (header + load commands + code + strings)
	//   0x4000..0x4FFF : __DATA_CONST (__objc_classlist, __objc_selrefs)
	//   0x5000..0x5FFF : __DATA (__objc_data, __objc_const)
	//   0x6000..0x6FFF : __LINKEDIT (chained fixups header)
	std::vector<uint8_t> img(0x7000, 0);

	const bool useChained = (opt.ptrMode != PointerMode::Plain);
	const uint32_t textSegCmdSz = 72 + 80;       // __TEXT + __text
	const uint32_t dataConstCmdSz = 72 + 80;     // __DATA_CONST + __objc_classlist
	const uint32_t dataCmdSz = 72;               // __DATA
	const uint32_t linkeditCmdSz = 72;           // __LINKEDIT
	const uint32_t chainedCmdSz = useChained ? 16 : 0;
	const uint32_t ncmds = useChained ? 5 : 4;
	const uint32_t sizeofcmds = textSegCmdSz + dataConstCmdSz + dataCmdSz + linkeditCmdSz + chainedCmdSz;

	// mach_header_64
	putLE32(img, 0, 0xFEEDFACFU);
	putLE32(img, 4, 0x01000007U); // CPU_TYPE_X86_64
	putLE32(img, 8, 3U);
	putLE32(img, 12, 2U); // MH_EXECUTE
	putLE32(img, 16, ncmds);
	putLE32(img, 20, sizeofcmds);

	size_t pos = 32;

	// LC_SEGMENT_64 __TEXT
	putLE32(img, pos, 0x19U);
	putLE32(img, pos + 4, textSegCmdSz);
	putStr16(img, pos + 8, "__TEXT");
	putLE64(img, pos + 24, kBaseVm);
	putLE64(img, pos + 32, 0x4000);
	putLE64(img, pos + 40, 0);
	putLE64(img, pos + 48, 0x4000);
	putLE32(img, pos + 64, 1);
	// section __TEXT,__text (0x0800..0x3000)
	putStr16(img, pos + 72, "__text");
	putStr16(img, pos + 72 + 16, "__TEXT");
	putLE64(img, pos + 72 + 32, kBaseVm + 0x0800);
	putLE64(img, pos + 72 + 40, 0x2800);
	putLE32(img, pos + 72 + 48, 0x0800);
	pos += textSegCmdSz;

	// LC_SEGMENT_64 __DATA_CONST
	putLE32(img, pos, 0x19U);
	putLE32(img, pos + 4, dataConstCmdSz);
	putStr16(img, pos + 8, "__DATA_CONST");
	putLE64(img, pos + 24, kBaseVm + 0x4000);
	putLE64(img, pos + 32, 0x1000);
	putLE64(img, pos + 40, 0x4000);
	putLE64(img, pos + 48, 0x1000);
	putLE32(img, pos + 64, 1);
	// section __DATA_CONST,__objc_classlist (2 classes = 16 bytes at 0x4000)
	putStr16(img, pos + 72, "__objc_classlist");
	putStr16(img, pos + 72 + 16, "__DATA_CONST");
	putLE64(img, pos + 72 + 32, kBaseVm + 0x4000);
	putLE64(img, pos + 72 + 40, 16);
	putLE32(img, pos + 72 + 48, 0x4000);
	pos += dataConstCmdSz;

	// LC_SEGMENT_64 __DATA
	putLE32(img, pos, 0x19U);
	putLE32(img, pos + 4, dataCmdSz);
	putStr16(img, pos + 8, "__DATA");
	putLE64(img, pos + 24, kBaseVm + 0x5000);
	putLE64(img, pos + 32, 0x1000);
	putLE64(img, pos + 40, 0x5000);
	putLE64(img, pos + 48, 0x1000);
	putLE32(img, pos + 64, 0);
	pos += dataCmdSz;

	// LC_SEGMENT_64 __LINKEDIT
	putLE32(img, pos, 0x19U);
	putLE32(img, pos + 4, linkeditCmdSz);
	putStr16(img, pos + 8, "__LINKEDIT");
	putLE64(img, pos + 24, kBaseVm + 0x6000);
	putLE64(img, pos + 32, 0x1000);
	putLE64(img, pos + 40, 0x6000);
	putLE64(img, pos + 48, 0x1000);
	putLE32(img, pos + 64, 0);
	pos += linkeditCmdSz;

	if (useChained) {
		putLE32(img, pos, 0x80000034U); // LC_DYLD_CHAINED_FIXUPS
		putLE32(img, pos + 4, 16);
		putLE32(img, pos + 8, 0x6000);
		putLE32(img, pos + 12, 0x100);
		// dyld_chained_fixups_header at 0x6000
		putLE32(img, 0x6000, 0);      // fixups_version
		putLE32(img, 0x6004, 0x20);   // starts_offset
		// dyld_chained_starts_in_image at 0x6020
		putLE32(img, 0x6020, 2);      // seg_count
		putLE32(img, 0x6024, 0);      // seg 0 (__TEXT) = none
		putLE32(img, 0x6028, 0x10);   // seg 1 starts at 0x6030
		// dyld_chained_starts_in_segment at 0x6030
		putLE32(img, 0x6030, 24);
		putLE16(img, 0x6034, 0x1000);
		putLE16(img, 0x6036, opt.ptrMode == PointerMode::ChainedOffset ? 6 : 2);
	}

	// Code bytes
	memcpy(img.data() + opt.welcomeCodeOff, kWelcomeOrig, sizeof(kWelcomeOrig));
	memcpy(img.data() + opt.helloCodeOff, kHelloOrig, sizeof(kHelloOrig));

	// Strings inside __TEXT (0x3100+)
	auto placeStr = [&](size_t off, const char *s) -> uint64_t {
		memcpy(img.data() + off, s, strlen(s) + 1);
		return kBaseVm + off;
	};
	const uint64_t otherClassNameVa = placeStr(0x3100, "OtherBuddyController");
	const uint64_t targetClassNameVa = placeStr(0x3140, opt.includeClass ? "MacBuddyWindowController" : "RenamedController");
	const uint64_t selInitVa = placeStr(0x3180, "init");
	const uint64_t selWelcomeVa = placeStr(0x31A0, "shouldSkipWelcomeToMac");
	const uint64_t selHelloVa = placeStr(0x31D0, "shouldShowHello");

	// Selrefs inside __DATA_CONST (0x4100+)
	putLE64(img, 0x4100, encodePtr(selInitVa, opt.ptrMode));
	putLE64(img, 0x4108, encodePtr(selWelcomeVa, opt.ptrMode));
	putLE64(img, 0x4110, encodePtr(selHelloVa, opt.ptrMode));

	// Class 0: OtherBuddyController at 0x5000, ro at 0x5100
	putLE64(img, 0x4000, encodePtr(kBaseVm + 0x5000, opt.ptrMode));
	putLE64(img, 0x5020, encodePtr(kBaseVm + 0x5100, opt.ptrMode)); // bits -> ro
	putLE64(img, 0x5118, encodePtr(otherClassNameVa, opt.ptrMode)); // ro.name

	// Class 1: MacBuddyWindowController at 0x5040, ro at 0x5200, method_list at 0x5300
	putLE64(img, 0x4008, encodePtr(kBaseVm + 0x5040, opt.ptrMode));
	putLE64(img, 0x5060, encodePtr(kBaseVm + 0x5200, opt.ptrMode) | 0x2ULL); // include tag bits
	putLE64(img, 0x5218, encodePtr(targetClassNameVa, opt.ptrMode));
	putLE64(img, 0x5220, encodePtr(kBaseVm + 0x5300, opt.ptrMode));

	const uint32_t methodCount = opt.includeHello ? 3U : 2U;
	const uint64_t mlVa = kBaseVm + 0x5300;
	if (opt.mlMode == MethodListMode::Classic24) {
		putLE32(img, 0x5300, 24U);
		putLE32(img, 0x5304, methodCount);

		// Method 0: init
		putLE64(img, 0x5308, encodePtr(selInitVa, opt.ptrMode));
		putLE64(img, 0x5318, encodePtr(kBaseVm + 0x0900, opt.ptrMode));
		// Method 1: shouldSkipWelcomeToMac
		putLE64(img, 0x5320, encodePtr(selWelcomeVa, opt.ptrMode));
		putLE64(img, 0x5330, encodePtr(kBaseVm + opt.welcomeCodeOff, opt.ptrMode));
		if (opt.includeHello) {
			// Method 2: shouldShowHello
			putLE64(img, 0x5338, encodePtr(selHelloVa, opt.ptrMode));
			putLE64(img, 0x5348, encodePtr(kBaseVm + opt.helloCodeOff, opt.ptrMode));
		}
	} else {
		const bool direct = (opt.mlMode == MethodListMode::RelativeDirect);
		const uint32_t flags = 0x80000000U | (direct ? 0x40000000U : 0U) | 12U;
		putLE32(img, 0x5300, flags);
		putLE32(img, 0x5304, methodCount);

		auto writeRelEntry = [&](uint32_t idx, uint64_t nameTargetVa, uint64_t impVa) {
			const size_t eoff = 0x5308 + idx * 12;
			const uint64_t entryVa = mlVa + 8 + idx * 12;
			const int32_t nameDelta = static_cast<int32_t>(static_cast<int64_t>(nameTargetVa) - static_cast<int64_t>(entryVa));
			const int32_t impDelta = static_cast<int32_t>(static_cast<int64_t>(impVa) - static_cast<int64_t>(entryVa + 8));
			putLE32(img, eoff, static_cast<uint32_t>(nameDelta));
			putLE32(img, eoff + 4, 0);
			putLE32(img, eoff + 8, static_cast<uint32_t>(impDelta));
		};

		writeRelEntry(0, direct ? selInitVa : (kBaseVm + 0x4100), kBaseVm + 0x0900);
		writeRelEntry(1, direct ? selWelcomeVa : (kBaseVm + 0x4108), kBaseVm + opt.welcomeCodeOff);
		if (opt.includeHello) {
			writeRelEntry(2, direct ? selHelloVa : (kBaseVm + 0x4110), kBaseVm + opt.helloCodeOff);
		}
	}

	return img;
}

std::vector<uint8_t> wrapFat32(const std::vector<uint8_t> &x86Slice, uint32_t x86Offset) {
	std::vector<uint8_t> fat(x86Offset + x86Slice.size(), 0);
	putBE32(fat, 0, 0xCAFEBABEU);
	putBE32(fat, 4, 2); // 2 archs: arm64e first, then x86_64
	// arch 0: arm64e
	putBE32(fat, 8, 0x0100000CU);
	putBE32(fat, 12, 0x80000002U);
	putBE32(fat, 16, 0x1000);
	putBE32(fat, 20, 0x1000);
	putBE32(fat, 24, 14);
	// arch 1: x86_64
	putBE32(fat, 28, 0x01000007U);
	putBE32(fat, 32, 3);
	putBE32(fat, 36, x86Offset);
	putBE32(fat, 40, static_cast<uint32_t>(x86Slice.size()));
	putBE32(fat, 44, 14);

	memcpy(fat.data() + x86Offset, x86Slice.data(), x86Slice.size());
	return fat;
}

std::vector<uint8_t> wrapFat64(const std::vector<uint8_t> &x86Slice, uint64_t x86Offset) {
	std::vector<uint8_t> fat(static_cast<size_t>(x86Offset) + x86Slice.size(), 0);
	putBE32(fat, 0, 0xCAFEBABFU);
	putBE32(fat, 4, 1);
	putBE32(fat, 8, 0x01000007U);
	putBE32(fat, 12, 3);
	putBE64(fat, 16, x86Offset);
	putBE64(fat, 24, x86Slice.size());
	putBE32(fat, 32, 14);
	memcpy(fat.data() + x86Offset, x86Slice.data(), x86Slice.size());
	return fat;
}

void testPathAndGateHelpers() {
	assert(setupfixup::isSetupAssistantPath(setupfixup::kSetupAssistantPath));
	assert(!setupfixup::isSetupAssistantPath(nullptr));
	assert(!setupfixup::isSetupAssistantPath("/Applications/Setup Assistant"));
	assert(setupfixup::isSetupAssistantBasename("Setup Assistant"));
	assert(!setupfixup::isSetupAssistantBasename("loginwindow"));
	assert(!setupfixup::isSetupAssistantBasename(nullptr));

	assert(setupfixup::shouldPatchNow(0, false));
	assert(setupfixup::shouldPatchNow(-1, false));
	assert(!setupfixup::shouldPatchNow(1, false));
	assert(!setupfixup::shouldPatchNow(2, false));
	assert(setupfixup::shouldPatchNow(2, true));
}

void testFat32ChainedOffsetAndPagePatching() {
	const FixtureOptions opt {
		PointerMode::ChainedOffset,
		MethodListMode::Classic24,
		0x1E5C,
		0x275B,
		true,
		true,
	};
	const auto slice = buildSyntheticMachO(opt);
	const auto fat = wrapFat32(slice, 0x4000);

	BufferReaderCtx ctx { fat.data(), fat.size() };
	setupfixup::ReadCallbacks reader { readFromBuffer, &ctx, fat.size() };
	setupfixup::ResolvedPlan plan {};
	assert(setupfixup::resolveSetupAssistantPlan(reader, plan, true, true));
	assert(plan.sliceOffset == 0x4000);
	assert(plan.skipWelcome.valid);
	assert(plan.skipWelcome.fileOffset == 0x4000 + 0x1E5C);
	assert(memcmp(plan.skipWelcome.expected, kWelcomeOrig, 6) == 0);
	assert(plan.showHello.valid);
	assert(plan.showHello.fileOffset == 0x4000 + 0x275B);
	assert(memcmp(plan.showHello.expected, kHelloOrig, 6) == 0);

	// Non-overlapping page stays untouched.
	assert(!setupfixup::rangeOverlapsPlan(0x4000, 0x1000, plan, true, true));

	// Welcome page (0x5000..0x5FFF) patches only skipWelcome.
	assert(setupfixup::rangeOverlapsPlan(0x5000, 0x1000, plan, true, true));
	std::vector<uint8_t> page(fat.begin() + 0x5000, fat.begin() + 0x6000);
	const auto r1 = setupfixup::applyPatchesToRange(0x5000, page.data(), page.size(), plan, true, true);
	assert(r1.appliedCount == 1 && r1.appliedWelcome && !r1.appliedHello && !r1.expectedMismatch);
	assert(memcmp(page.data() + 0xE5C, setupfixup::kReturnTrueCode, 6) == 0);

	// Re-applying on already patched page rejects with expectedMismatch and makes no changes.
	const auto r1Again = setupfixup::applyPatchesToRange(0x5000, page.data(), page.size(), plan, true, true);
	assert(r1Again.appliedCount == 0 && r1Again.expectedMismatch);

	// Multi-page range (like _cs_validate_range) patches both Welcome and Hello in one call.
	std::vector<uint8_t> chunk(fat.begin() + 0x5000, fat.begin() + 0x7000);
	const auto rBoth = setupfixup::applyPatchesToRange(0x5000, chunk.data(), chunk.size(), plan, true, true);
	assert(rBoth.appliedCount == 2 && rBoth.appliedWelcome && rBoth.appliedHello && !rBoth.expectedMismatch);
	assert(memcmp(chunk.data() + 0xE5C, setupfixup::kReturnTrueCode, 6) == 0);
	assert(memcmp(chunk.data() + 0x175B, setupfixup::kReturnFalseCode, 6) == 0);
}

void testPageBoundaryStraddlingPatch() {
	// Place shouldSkipWelcomeToMac at 0x0FFD inside slice -> 0x4FFD in fat file,
	// straddling 0x4000..0x4FFF (3 bytes) and 0x5000..0x5FFF (3 bytes).
	const FixtureOptions opt {
		PointerMode::Plain,
		MethodListMode::Classic24,
		0x0FFD,
		0x1800,
		true,
		true,
	};
	const auto slice = buildSyntheticMachO(opt);
	const auto fat = wrapFat32(slice, 0x4000);

	BufferReaderCtx ctx { fat.data(), fat.size() };
	setupfixup::ReadCallbacks reader { readFromBuffer, &ctx, fat.size() };
	setupfixup::ResolvedPlan plan {};
	assert(setupfixup::resolveSetupAssistantPlan(reader, plan, true, false));
	assert(plan.skipWelcome.valid && !plan.showHello.valid);
	assert(plan.skipWelcome.fileOffset == 0x4FFD);

	std::vector<uint8_t> page0(fat.begin() + 0x4000, fat.begin() + 0x5000);
	std::vector<uint8_t> page1(fat.begin() + 0x5000, fat.begin() + 0x6000);
	const auto r0 = setupfixup::applyPatchesToRange(0x4000, page0.data(), page0.size(), plan, true, false);
	const auto r1 = setupfixup::applyPatchesToRange(0x5000, page1.data(), page1.size(), plan, true, false);
	assert(r0.appliedCount == 1 && r0.appliedWelcome);
	assert(r1.appliedCount == 1 && r1.appliedWelcome);
	assert(memcmp(page0.data() + 0xFFD, setupfixup::kReturnTrueCode, 3) == 0);
	assert(memcmp(page1.data() + 0x000, setupfixup::kReturnTrueCode + 3, 3) == 0);
}

void testFat64AndRelativeMethodLists() {
	for (const MethodListMode mlMode : { MethodListMode::RelativeDirect, MethodListMode::RelativeSelRef }) {
		const FixtureOptions opt {
			PointerMode::ChainedAbsolute,
			mlMode,
			0x1120,
			0x1340,
			true,
			true,
		};
		const auto slice = buildSyntheticMachO(opt);
		const auto fat = wrapFat64(slice, 0x4000);

		BufferReaderCtx ctx { fat.data(), fat.size() };
		setupfixup::ReadCallbacks reader { readFromBuffer, &ctx, fat.size() };
		setupfixup::ResolvedPlan plan {};
		assert(setupfixup::resolveSetupAssistantPlan(reader, plan, true, true));
		assert(plan.skipWelcome.valid && plan.skipWelcome.fileOffset == 0x4000 + 0x1120);
		assert(plan.showHello.valid && plan.showHello.fileOffset == 0x4000 + 0x1340);
	}
}

void testThinMachOAndMalformedInputs() {
	// Thin Mach-O without Hello still succeeds when Welcome is found.
	const FixtureOptions opt {
		PointerMode::Plain,
		MethodListMode::Classic24,
		0x0A00,
		0x0B00,
		false,
		true,
	};
	const auto thin = buildSyntheticMachO(opt);
	BufferReaderCtx ctx { thin.data(), thin.size() };
	setupfixup::ReadCallbacks reader { readFromBuffer, &ctx, thin.size() };
	setupfixup::ResolvedPlan plan {};
	assert(setupfixup::resolveSetupAssistantPlan(reader, plan, true, true));
	assert(plan.skipWelcome.valid && plan.skipWelcome.fileOffset == 0x0A00);
	assert(!plan.showHello.valid);

	// Missing MacBuddyWindowController class fails cleanly.
	const FixtureOptions noClassOpt {
		PointerMode::Plain,
		MethodListMode::Classic24,
		0x0A00,
		0x0B00,
		true,
		false,
	};
	const auto noClass = buildSyntheticMachO(noClassOpt);
	BufferReaderCtx noClassCtx { noClass.data(), noClass.size() };
	setupfixup::ReadCallbacks noClassReader { readFromBuffer, &noClassCtx, noClass.size() };
	assert(!setupfixup::resolveSetupAssistantPlan(noClassReader, plan, true, true));
	assert(strcmp(plan.error, "class-not-found") == 0);

	// Truncated / garbage inputs never crash.
	const uint8_t tiny[12] = { 0xCA, 0xFE, 0xBA, 0xBE, 0x00, 0x00, 0x00, 0x01, 0, 0, 0, 0 };
	BufferReaderCtx tinyCtx { tiny, sizeof(tiny) };
	setupfixup::ReadCallbacks tinyReader { readFromBuffer, &tinyCtx, sizeof(tiny) };
	assert(!setupfixup::resolveSetupAssistantPlan(tinyReader, plan, true, true));

	// Extreme relative offsets (INT32_MIN) must fail bounds checks cleanly without UB.
	auto extremeRel = buildSyntheticMachO(FixtureOptions {
		PointerMode::ChainedAbsolute,
		MethodListMode::RelativeDirect,
		0x1120,
		0x1340,
		true,
		true,
	});
	putLE32(extremeRel, 0x5308, 0x80000000U); // INT32_MIN nameDelta
	putLE32(extremeRel, 0x5308 + 8, 0x80000000U); // INT32_MIN impDelta
	putLE32(extremeRel, 0x5308 + 12, 0x80000000U);
	putLE32(extremeRel, 0x5308 + 12 + 8, 0x80000000U);
	BufferReaderCtx extremeCtx { extremeRel.data(), extremeRel.size() };
	setupfixup::ReadCallbacks extremeReader { readFromBuffer, &extremeCtx, extremeRel.size() };
	assert(!setupfixup::resolveSetupAssistantPlan(extremeReader, plan, true, true));

	// Overflow-guarded range checks.
	assert(!setupfixup::rangeOverlapsPlan(UINT64_MAX - 2, 16, plan, true, true));
	uint8_t dummy[8] {};
	const auto rOv = setupfixup::applyPatchesToRange(UINT64_MAX - 2, dummy, sizeof(dummy), plan, true, true);
	assert(rOv.appliedCount == 0);
}

} // namespace

int main() {
	testPathAndGateHelpers();
	testFat32ChainedOffsetAndPagePatching();
	testPageBoundaryStraddlingPatch();
	testFat64AndRelativeMethodLists();
	testThinMachOAndMalformedInputs();
	printf("SetupAssistantFixup policy tests passed.\n");
	return 0;
}
