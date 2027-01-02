// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "bt_policy.hpp"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fstream>
#include <vector>

namespace {

int gFailures = 0;

void expect(bool cond, const char *msg) {
	if (!cond) {
		fprintf(stderr, "FAIL: %s\n", msg);
		++gFailures;
	}
}

void writeLE32(std::vector<uint8_t> &buf, size_t off, uint32_t v) {
	buf[off] = static_cast<uint8_t>(v & 0xFFU);
	buf[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
	buf[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFFU);
	buf[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFFU);
}

void writeLE64(std::vector<uint8_t> &buf, size_t off, uint64_t v) {
	writeLE32(buf, off, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
	writeLE32(buf, off + 4, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFULL));
}

void writeBE32(std::vector<uint8_t> &buf, size_t off, uint32_t v) {
	buf[off] = static_cast<uint8_t>((v >> 24) & 0xFFU);
	buf[off + 1] = static_cast<uint8_t>((v >> 16) & 0xFFU);
	buf[off + 2] = static_cast<uint8_t>((v >> 8) & 0xFFU);
	buf[off + 3] = static_cast<uint8_t>(v & 0xFFU);
}

void writeBE64(std::vector<uint8_t> &buf, size_t off, uint64_t v) {
	writeBE32(buf, off, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFULL));
	writeBE32(buf, off + 4, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
}

uint32_t readLE32(const uint8_t *p) {
	return static_cast<uint32_t>(p[0]) |
	       (static_cast<uint32_t>(p[1]) << 8) |
	       (static_cast<uint32_t>(p[2]) << 16) |
	       (static_cast<uint32_t>(p[3]) << 24);
}

struct VecReader {
	const std::vector<uint8_t> *data;
};

bool readFromVec(void *ctx, uint64_t offset, void *dst, size_t size) {
	const auto *vr = static_cast<const VecReader *>(ctx);
	if (vr == nullptr || vr->data == nullptr)
		return false;
	if (offset > vr->data->size() || size > vr->data->size() - offset)
		return false;
	memcpy(dst, vr->data->data() + offset, size);
	return true;
}

struct SynthOptions {
	bool montereyStyle = false;
	bool duplicateAdv = false;
	bool duplicateUsb = false;
	bool breakUnlock = false;
	bool breakDtor = false;
	bool breakAfterMul = false;
	bool breakUsbGlobal = false;
	size_t advSiteOffsetInText = 0x1000;
	size_t usbLeaOffsetInText = 0x1800;
};

struct SynthImage {
	std::vector<uint8_t> bytes;
	uint64_t textFileOff = 0;
	uint64_t textVmAddr = 0;
	uint64_t advFileOff = 0;
	uint64_t usbFileOff = 0;
	uint64_t dispatchAsyncVa = 0;
	uint64_t dispatchAfterVa = 0;
	uint64_t exitStubVa = 0;
};

void emitAdvSite(std::vector<uint8_t> &img, size_t textOff, uint64_t textVm,
                 size_t relInText, bool montereyStyle,
                 uint64_t unlockVa, uint64_t asyncVa, uint64_t dtorVa) {
	uint8_t *p = img.data() + textOff + relInText;
	const uint64_t anchorVa = textVm + relInText;

	// [-19..-14): movl $1, %edi
	p[0] = 0xBF; p[1] = 0x01; p[2] = 0x00; p[3] = 0x00; p[4] = 0x00;
	// [-14..-9): callq dummy
	p[5] = 0xE8; writeLE32(img, textOff + relInText + 6, 0);
	// [-9..-5): leaq -0x50(%rbp), %rdi
	p[10] = 0x48; p[11] = 0x8D; p[12] = 0x7D; p[13] = 0xB0;
	// [-5..0): callq StackLock::unlock
	p[14] = 0xE8;
	writeLE32(img, textOff + relInText + 15, static_cast<uint32_t>(static_cast<int32_t>(unlockVa - (anchorVa + 19))));

	const size_t sOff = textOff + relInText + 19;
	uint8_t *s = img.data() + sOff;
	const uint64_t siteVa = anchorVa + 19;

	if (montereyStyle) {
		// movq 0x30(%r13), %rdi
		s[0] = 0x49; s[1] = 0x8B; s[2] = 0x7D; s[3] = 0x30;
	} else {
		// movq 0x38(%rbx), %rdi
		s[0] = 0x48; s[1] = 0x8B; s[2] = 0x7B; s[3] = 0x38;
	}
	// movq _NSConcreteStackBlock(%rip), %rax
	s[4] = 0x48; s[5] = 0x8B; s[6] = 0x05; writeLE32(img, sOff + 7, 0x112233U);
	// leaq -0x98(%rbp), %rsi
	s[11] = 0x48; s[12] = 0x8D; s[13] = 0xB5; writeLE32(img, sOff + 14, 0xFFFFFF68U);
	// movq %rax, (%rsi)
	s[18] = 0x48; s[19] = 0x89; s[20] = 0x06;
	// movl $0xc0000000, %eax
	s[21] = 0xB8; writeLE32(img, sOff + 22, 0xC0000000U);
	// movq %rax, 0x8(%rsi)
	s[26] = 0x48; s[27] = 0x89; s[28] = 0x46; s[29] = 0x08;
	// leaq invoke(%rip), %rax
	s[30] = 0x48; s[31] = 0x8D; s[32] = 0x05; writeLE32(img, sOff + 33, 0x1DDU);
	// movq %rax, 0x10(%rsi)
	s[37] = 0x48; s[38] = 0x89; s[39] = 0x46; s[40] = 0x10;
	// leaq desc(%rip), %rax
	s[41] = 0x48; s[42] = 0x8D; s[43] = 0x05; writeLE32(img, sOff + 44, 0x445566U);
	// movq %rax, 0x18(%rsi)
	s[48] = 0x48; s[49] = 0x89; s[50] = 0x46; s[51] = 0x18;
	if (montereyStyle) {
		// movq %r13, 0x20(%rsi)
		s[52] = 0x4C; s[53] = 0x89; s[54] = 0x6E; s[55] = 0x20;
	} else {
		// movq %rbx, 0x20(%rsi)
		s[52] = 0x48; s[53] = 0x89; s[54] = 0x5E; s[55] = 0x20;
	}
	// callq DispatchQueue::async
	s[56] = 0xE8;
	writeLE32(img, sOff + 57, static_cast<uint32_t>(static_cast<int32_t>(asyncVa - (siteVa + 61))));
	// leaq -0x50(%rbp), %rdi
	s[61] = 0x48; s[62] = 0x8D; s[63] = 0x7D; s[64] = 0xB0;
	// callq StackLock::~StackLock
	s[65] = 0xE8;
	writeLE32(img, sOff + 66, static_cast<uint32_t>(static_cast<int32_t>(dtorVa - (siteVa + 70))));
}

void emitUsbSite(std::vector<uint8_t> &img, size_t textOff, uint64_t textVm,
                 size_t leaRelInText, bool montereyStyle, bool wrongStoreGlobal,
                 uint64_t activeStrVa, uint64_t globalVa) {
	const size_t leaOff = textOff + leaRelInText;
	const uint64_t leaVa = textVm + leaRelInText;
	uint8_t *p = img.data() + leaOff;

	// [-9..-2): cmpq global(%rip), %rbx (Tahoe) or cmpq %r15, global(%rip) (Monterey)
	if (montereyStyle) {
		p[-9] = 0x4C; p[-8] = 0x39; p[-7] = 0x3D;
	} else {
		p[-9] = 0x48; p[-8] = 0x3B; p[-7] = 0x1D;
	}
	writeLE32(img, leaOff - 6, static_cast<uint32_t>(static_cast<int32_t>(globalVa - (leaVa - 2))));
	// [-2..0): jne +0x19
	p[-2] = 0x75; p[-1] = 0x19;
	// [0..+7): leaq activeStr(%rip), %rdi
	p[0] = 0x48; p[1] = 0x8D; p[2] = 0x3D;
	writeLE32(img, leaOff + 3, static_cast<uint32_t>(static_cast<int32_t>(activeStrVa - (leaVa + 7))));
	// [+7..+9): xorl %eax, %eax
	p[7] = 0x31; p[8] = 0xC0;
	// [+9..+14): callq OI_Printf
	p[9] = 0xE8; writeLE32(img, leaOff + 10, 0);
	// [+14..+25): movq $0x0, global(%rip)
	p[14] = 0x48; p[15] = 0xC7; p[16] = 0x05;
	const uint64_t storeTarget = wrongStoreGlobal ? (globalVa + 8ULL) : globalVa;
	writeLE32(img, leaOff + 17, static_cast<uint32_t>(static_cast<int32_t>(storeTarget - (leaVa + 25))));
	writeLE32(img, leaOff + 21, 0);
}

SynthImage buildSyntheticBluetoothd(const SynthOptions &opt = {}) {
	SynthImage out {};
	constexpr uint64_t kBaseVm = 0x100000000ULL;
	constexpr size_t kTextOff = 0x1000;
	constexpr size_t kTextSize = 0x5000;
	constexpr size_t kStubsOff = 0x6000;
	constexpr size_t kStubsSize = 4 * 6;
	constexpr size_t kCstrOff = 0x6100;
	constexpr size_t kCstrSize = 0x200;
	constexpr size_t kSymOff = 0x6400;
	constexpr size_t kIndOff = 0x6500;
	constexpr size_t kStrOff = 0x6600;
	constexpr size_t kTotalSize = 0x6800;

	out.bytes.assign(kTotalSize, 0xCC);
	out.textFileOff = kTextOff;
	out.textVmAddr = kBaseVm + kTextOff;

	// Mach-O 64 header
	constexpr uint32_t kSegCmdSize = 72 + 3 * 80;
	constexpr uint32_t kSymCmdSize = 24;
	constexpr uint32_t kDysymCmdSize = 80;
	constexpr uint32_t kSizeofCmds = kSegCmdSize + kSymCmdSize + kDysymCmdSize;

	writeLE32(out.bytes, 0, 0xFEEDFACFU);
	writeLE32(out.bytes, 4, 0x01000007U); // x86_64
	writeLE32(out.bytes, 8, 3U);
	writeLE32(out.bytes, 12, 2U); // MH_EXECUTE
	writeLE32(out.bytes, 16, 3U); // ncmds
	writeLE32(out.bytes, 20, kSizeofCmds);
	writeLE32(out.bytes, 24, 0);
	writeLE32(out.bytes, 28, 0);

	// LC_SEGMENT_64 (__TEXT)
	size_t cmd = 32;
	memset(out.bytes.data() + cmd, 0, kSizeofCmds);
	writeLE32(out.bytes, cmd, 0x19U);
	writeLE32(out.bytes, cmd + 4, kSegCmdSize);
	memcpy(out.bytes.data() + cmd + 8, "__TEXT", 6);
	writeLE64(out.bytes, cmd + 24, kBaseVm);
	writeLE64(out.bytes, cmd + 32, kTotalSize);
	writeLE64(out.bytes, cmd + 40, 0);
	writeLE64(out.bytes, cmd + 48, kTotalSize);
	writeLE32(out.bytes, cmd + 56, 5U);
	writeLE32(out.bytes, cmd + 60, 5U);
	writeLE32(out.bytes, cmd + 64, 3U); // nsects

	auto writeSect = [&](size_t idx, const char *sname, uint64_t off, uint64_t sz, uint32_t r1, uint32_t r2) {
		const size_t s = cmd + 72 + idx * 80;
		memcpy(out.bytes.data() + s, sname, strlen(sname));
		memcpy(out.bytes.data() + s + 16, "__TEXT", 6);
		writeLE64(out.bytes, s + 32, kBaseVm + off);
		writeLE64(out.bytes, s + 40, sz);
		writeLE32(out.bytes, s + 48, static_cast<uint32_t>(off));
		writeLE32(out.bytes, s + 68, r1);
		writeLE32(out.bytes, s + 72, r2);
	};
	writeSect(0, "__text", kTextOff, kTextSize, 0, 0);
	writeSect(1, "__stubs", kStubsOff, kStubsSize, 0, 6);
	writeSect(2, "__cstring", kCstrOff, kCstrSize, 0, 0);

	cmd += kSegCmdSize;
	// LC_SYMTAB
	writeLE32(out.bytes, cmd, 0x2U);
	writeLE32(out.bytes, cmd + 4, kSymCmdSize);
	writeLE32(out.bytes, cmd + 8, kSymOff);
	writeLE32(out.bytes, cmd + 12, 4U);
	writeLE32(out.bytes, cmd + 16, kStrOff);
	writeLE32(out.bytes, cmd + 20, 0x100U);

	cmd += kSymCmdSize;
	// LC_DYSYMTAB
	writeLE32(out.bytes, cmd, 0xBU);
	writeLE32(out.bytes, cmd + 4, kDysymCmdSize);
	writeLE32(out.bytes, cmd + 56, kIndOff);
	writeLE32(out.bytes, cmd + 60, 4U);

	// Populate stubs, symtab, indirectsymtab, strtab
	const char *stubNames[4] = { "_dispatch_after", "_dispatch_async", "_dispatch_time", "_exit" };
	memset(out.bytes.data() + kStrOff, 0, 0x100);
	uint32_t strCursor = 1;
	for (uint32_t i = 0; i < 4; ++i) {
		const size_t nlen = strlen(stubNames[i]) + 1;
		memcpy(out.bytes.data() + kStrOff + strCursor, stubNames[i], nlen);
		memset(out.bytes.data() + kSymOff + i * 16, 0, 16);
		writeLE32(out.bytes, kSymOff + i * 16, strCursor);
		writeLE32(out.bytes, kIndOff + i * 4, i);
		// Stub bytes: FF 25 00 00 00 00
		const size_t st = kStubsOff + i * 6;
		out.bytes[st] = 0xFF;
		out.bytes[st + 1] = 0x25;
		writeLE32(out.bytes, st + 2, 0);
		strCursor += static_cast<uint32_t>(nlen);
	}

	const uint64_t dispatchAfterStubVa = kBaseVm + kStubsOff + 0;
	const uint64_t dispatchAsyncStubVa = kBaseVm + kStubsOff + 6;
	const uint64_t dispatchTimeStubVa = kBaseVm + kStubsOff + 12;
	const uint64_t exitStubVa = kBaseVm + kStubsOff + 18;
	out.exitStubVa = exitStubVa;

	// __cstring
	memset(out.bytes.data() + kCstrOff, 0, kCstrSize);
	const char *prefixStr = "prefix\0";
	memcpy(out.bytes.data() + kCstrOff, prefixStr, 7);
	const size_t activeStrOff = kCstrOff + 7;
	memcpy(out.bytes.data() + activeStrOff, btdfx::kActiveDeviceDestroyString,
	       strlen(btdfx::kActiveDeviceDestroyString) + 1);
	const uint64_t activeStrVa = kBaseVm + activeStrOff;

	// Place StackLock::unlock at text+0x100, StackLock::~StackLock at text+0x140
	const uint64_t unlockVa = out.textVmAddr + 0x100;
	const uint64_t dtorVa = out.textVmAddr + 0x140;
	{
		uint8_t *u = out.bytes.data() + kTextOff + 0x100;
		u[0] = 0x55; u[1] = 0x48; u[2] = 0x89; u[3] = 0xE5;
		u[4] = 0xC6; u[5] = 0x07; u[6] = opt.breakUnlock ? 0x01 : 0x00;
		u[7] = 0x5D; u[8] = 0xC3;

		uint8_t *d = out.bytes.data() + kTextOff + 0x140;
		d[0] = 0x55; d[1] = 0x48; d[2] = 0x89; d[3] = 0xE5;
		d[4] = 0x80; d[5] = 0x3F;
		if (opt.montereyStyle) {
			d[6] = 0x00; d[7] = 0x74; d[8] = 0x09;
		} else {
			d[6] = 0x01; d[7] = 0x75; d[8] = 0x09;
		}
		d[18] = opt.breakDtor ? 0x90 : 0x5D;
		d[19] = 0xC3;
	}

	// Place DispatchQueue::async at text+0x200 and DispatchQueue::after at text+0x2C8 (+0xC8)
	const uint64_t asyncVa = out.textVmAddr + 0x200;
	const uint64_t afterVa = out.textVmAddr + 0x2C8;
	out.dispatchAsyncVa = asyncVa;
	out.dispatchAfterVa = afterVa;
	{
		uint8_t *a = out.bytes.data() + kTextOff + 0x200;
		a[0] = 0x55; a[1] = 0x48; a[2] = 0x89; a[3] = 0xE5;
		a[20] = 0xE8;
		writeLE32(out.bytes, kTextOff + 0x200 + 21,
		          static_cast<uint32_t>(static_cast<int32_t>(dispatchAsyncStubVa - (asyncVa + 25))));

		uint8_t *f = out.bytes.data() + kTextOff + 0x2C8;
		f[0] = 0x55; f[1] = 0x48; f[2] = 0x89; f[3] = 0xE5;
		// imulq $1000000, %rsi, %r15 -> 4C 69 FE 40 42 0F 00
		f[16] = 0x4C; f[17] = 0x69; f[18] = 0xFE;
		writeLE32(out.bytes, kTextOff + 0x2C8 + 19, opt.breakAfterMul ? 1000U : 1000000U);
		f[37] = 0xE8;
		writeLE32(out.bytes, kTextOff + 0x2C8 + 38,
		          static_cast<uint32_t>(static_cast<int32_t>(dispatchTimeStubVa - (afterVa + 42))));
		f[52] = 0xE8;
		writeLE32(out.bytes, kTextOff + 0x2C8 + 53,
		          static_cast<uint32_t>(static_cast<int32_t>(dispatchAfterStubVa - (afterVa + 57))));
	}

	// Emit LeBroadcaster adv-retry site
	emitAdvSite(out.bytes, kTextOff, out.textVmAddr, opt.advSiteOffsetInText,
	            opt.montereyStyle, unlockVa, asyncVa, dtorVa);
	out.advFileOff = kTextOff + opt.advSiteOffsetInText + 19;
	if (opt.duplicateAdv) {
		emitAdvSite(out.bytes, kTextOff, out.textVmAddr, opt.advSiteOffsetInText + 0x200,
		            opt.montereyStyle, unlockVa, asyncVa, dtorVa);
	}

	// Emit BTDeviceDestroy active-device site
	constexpr uint64_t kGlobalTransportVa = kBaseVm + 0x500000ULL;
	emitUsbSite(out.bytes, kTextOff, out.textVmAddr, opt.usbLeaOffsetInText,
	            opt.montereyStyle, opt.breakUsbGlobal, activeStrVa, kGlobalTransportVa);
	out.usbFileOff = kTextOff + opt.usbLeaOffsetInText + 14;
	if (opt.duplicateUsb) {
		emitUsbSite(out.bytes, kTextOff, out.textVmAddr, opt.usbLeaOffsetInText + 0x200,
		            opt.montereyStyle, false, activeStrVa, kGlobalTransportVa);
	}

	return out;
}

std::vector<uint8_t> wrapInFat32(const std::vector<uint8_t> &x86Slice, uint32_t x86Off) {
	std::vector<uint8_t> fat(x86Off + x86Slice.size(), 0);
	writeBE32(fat, 0, 0xCAFEBABEU);
	writeBE32(fat, 4, 2U); // arm64e + x86_64
	// Entry 0: arm64e dummy
	writeBE32(fat, 8, 0x0100000CU);
	writeBE32(fat, 12, 2U);
	writeBE32(fat, 16, 0x1000U);
	writeBE32(fat, 20, 0x100U);
	writeBE32(fat, 24, 12U);
	// Entry 1: x86_64
	writeBE32(fat, 28, 0x01000007U);
	writeBE32(fat, 32, 3U);
	writeBE32(fat, 36, x86Off);
	writeBE32(fat, 40, static_cast<uint32_t>(x86Slice.size()));
	writeBE32(fat, 44, 12U);
	memcpy(fat.data() + x86Off, x86Slice.data(), x86Slice.size());
	return fat;
}

std::vector<uint8_t> wrapInFat64(const std::vector<uint8_t> &x86Slice, uint64_t x86Off) {
	std::vector<uint8_t> fat(static_cast<size_t>(x86Off) + x86Slice.size(), 0);
	writeBE32(fat, 0, 0xCAFEBABFU);
	writeBE32(fat, 4, 1U);
	writeBE32(fat, 8, 0x01000007U);
	writeBE32(fat, 12, 3U);
	writeBE64(fat, 16, x86Off);
	writeBE64(fat, 24, x86Slice.size());
	writeBE32(fat, 32, 12U);
	memcpy(fat.data() + x86Off, x86Slice.data(), x86Slice.size());
	return fat;
}

void testHelpers() {
	expect(btdfx::isBluetoothdPath("/usr/sbin/bluetoothd"), "exact bluetoothd path");
	expect(!btdfx::isBluetoothdPath("/usr/sbin/bluetoothd2"), "reject suffix path");
	expect(!btdfx::isBluetoothdPath(nullptr), "reject null path");
	expect(btdfx::isBluetoothdBasename("bluetoothd"), "exact basename");
	expect(!btdfx::isBluetoothdBasename("BlueTool"), "reject other basename");
	expect(!btdfx::isBluetoothdBasename(nullptr), "reject null basename");

	expect(btdfx::clampRetryDelayMs(0) == btdfx::kMinRetryDelayMs, "clamp 0 -> min");
	expect(btdfx::clampRetryDelayMs(199) == btdfx::kMinRetryDelayMs, "clamp 199 -> min");
	expect(btdfx::clampRetryDelayMs(200) == 200U, "preserve min");
	expect(btdfx::clampRetryDelayMs(2000) == 2000U, "preserve default");
	expect(btdfx::clampRetryDelayMs(60000) == 60000U, "preserve max");
	expect(btdfx::clampRetryDelayMs(999999) == btdfx::kMaxRetryDelayMs, "clamp high -> max");

	expect(strcmp(btdfx::selectHostModel("MacPro6,1", "MacBookPro11,4"), "MacPro6,1") == 0, "dtModel preferred");
	expect(strcmp(btdfx::selectHostModel("", "MacBookPro11,4"), "MacBookPro11,4") == 0, "fallback to liluModel");
	expect(strcmp(btdfx::selectHostModel(nullptr, nullptr), "") == 0, "null models -> empty");

	// Known USB-Bluetooth Intel Macs
	expect(btdfx::isKnownUsbBluetoothMacModel("MacBookPro11,4"), "MBP11,4 is USB BT");
	expect(btdfx::isKnownUsbBluetoothMacModel("MacBookPro12,1"), "MBP12,1 is USB BT");
	expect(btdfx::isKnownUsbBluetoothMacModel("MacPro6,1"), "MacPro6,1 is USB BT");
	expect(btdfx::isKnownUsbBluetoothMacModel("MacBookAir7,2"), "MBA7,2 is USB BT");
	expect(btdfx::isKnownUsbBluetoothMacModel("MacBook7,1"), "MacBook7,1 is USB BT");
	expect(btdfx::isKnownUsbBluetoothMacModel("Macmini7,1"), "Macmini7,1 is USB BT");
	expect(btdfx::isKnownUsbBluetoothMacModel("iMac18,2"), "iMac18,2 (BRCM20703 USB) is USB BT");
	expect(btdfx::isKnownUsbBluetoothMacModel("iMac19,2"), "iMac19,2 (BRCM20703 USB) is USB BT");
	// UART, T2, Apple Silicon, VM, and malformed models must NOT match
	expect(!btdfx::isKnownUsbBluetoothMacModel("MacBook8,1"), "MacBook8,1 is UART");
	expect(!btdfx::isKnownUsbBluetoothMacModel("MacBookPro13,3"), "MBP13,3 is BRCM20703 UART");
	expect(!btdfx::isKnownUsbBluetoothMacModel("MacBookPro14,3"), "MBP14,3 is BRCM20703 UART");
	expect(!btdfx::isKnownUsbBluetoothMacModel("MacBookPro15,1"), "MBP15,1 is T2 UART");
	expect(!btdfx::isKnownUsbBluetoothMacModel("MacBookPro16,1"), "MBP16,1 is T2 UART");
	expect(!btdfx::isKnownUsbBluetoothMacModel("MacBookAir8,1"), "MBA8,1 is T2 UART");
	expect(!btdfx::isKnownUsbBluetoothMacModel("Macmini8,1"), "Macmini8,1 is T2 UART");
	expect(!btdfx::isKnownUsbBluetoothMacModel("iMac20,1"), "iMac20,1 is T2 UART");
	expect(!btdfx::isKnownUsbBluetoothMacModel("iMacPro1,1"), "iMacPro1,1 is T2 UART");
	expect(!btdfx::isKnownUsbBluetoothMacModel("MacPro7,1"), "MacPro7,1 is T2 UART");
	expect(!btdfx::isKnownUsbBluetoothMacModel("Mac14,7"), "Apple Silicon not USB BT");
	expect(!btdfx::isKnownUsbBluetoothMacModel("VirtualMac2,1"), "VM not USB BT");
	expect(!btdfx::isKnownUsbBluetoothMacModel("MacPro6,1x"), "reject trailing junk");
	expect(!btdfx::isKnownUsbBluetoothMacModel("MacPro6"), "reject missing minor");
	expect(!btdfx::isKnownUsbBluetoothMacModel(nullptr), "reject null model");

	// USB Bluetooth HCI controller matcher
	expect(btdfx::isBluetoothUsbDevice(0x05AC, 0x828D, 0xFF, 0x01, 0x01), "Apple MacPro6,1 BCM20702B0 USB");
	expect(btdfx::isBluetoothUsbDevice(0x05AC, 0x8290, 0xFF, 0x01, 0x01), "Apple MBP11,4 BCM20703A1 USB");
	expect(btdfx::isBluetoothUsbDevice(0x0A5C, 0x21E8, 0xFF, 0x01, 0x01), "Broadcom USB BT dongle");
	expect(btdfx::isBluetoothUsbDevice(0x0A12, 0x0001, 0xE0, 0x01, 0x01), "Standard USB-IF CSR BT dongle");
	expect(btdfx::isBluetoothUsbDevice(0x0E8D, 0x7922, 0xEF, 0x02, 0x01), "MediaTek MT7922 IAD BT dongle");
	expect(btdfx::isBluetoothUsbDevice(0x0489, 0xE0D8, 0xEF, 0x02, 0x01), "Foxconn MT7922 IAD BT dongle");
	expect(!btdfx::isBluetoothUsbDevice(0x05AC, 0x8600, 0xEF, 0x02, 0x01), "ignore Apple T1/T2 iBridge IAD");
	expect(!btdfx::isBluetoothUsbDevice(0x05AC, 0x110A, 0xE0, 0x01, 0x01), "ignore Apple USB-C audio adapter");
	expect(!btdfx::isBluetoothUsbDevice(0x0451, 0x3410, 0xE0, 0x01, 0x01), "ignore TI USB device");
	expect(!btdfx::isBluetoothUsbDevice(0x0A5C, 0x4500, 0x09, 0x00, 0x00), "ignore BRCM20702 USB Hub");
	expect(!btdfx::isBluetoothUsbDevice(0x1234, 0x5678, 0xFF, 0x01, 0x01), "ignore non-Apple/Broadcom vendor-specific");

	// Hardware gating
	expect(!btdfx::shouldPatchForHardware(false, 0, false, false), "dormant on UART/T2/VM without USB BT");
	expect(btdfx::shouldPatchForHardware(true, 0, false, false), "active on known USB BT Mac before hub enum");
	expect(btdfx::shouldPatchForHardware(false, 1, false, false), "active when USB BT device is present");
	expect(btdfx::shouldPatchForHardware(false, 0, true, false), "stays active across transient USB disconnect");
	expect(btdfx::shouldPatchForHardware(false, 0, false, true), "active when -btdfxforce is set");
}

void testSyntheticTahoeAndMonterey() {
	std::vector<uint8_t> scratch(65536, 0);

	for (int style = 0; style < 2; ++style) {
		SynthOptions opt {};
		opt.montereyStyle = (style == 1);
		SynthImage img = buildSyntheticBluetoothd(opt);

		VecReader vr { &img.bytes };
		btdfx::ReadCallbacks cb { readFromVec, &vr, img.bytes.size() };
		btdfx::ResolvedPlan plan {};
		btdfx::ResolveOptions ropts { true, true, 5000U };

		const bool ok = btdfx::resolveBluetoothdPlan(cb, scratch.data(), scratch.size(), plan, ropts);
		expect(ok, style ? "Monterey synthetic resolve" : "Tahoe synthetic resolve");
		expect(plan.advRetry.valid && plan.advRetry.fileOffset == img.advFileOff, "adv fileOffset exact");
		expect(plan.usbExit.valid && plan.usbExit.fileOffset == img.usbFileOff, "usb fileOffset exact");
		expect(plan.dispatchAsyncVa == img.dispatchAsyncVa, "dispatchAsyncVa exact");
		expect(plan.dispatchAfterVa == img.dispatchAfterVa, "dispatchAfterVa exact");
		expect(plan.exitStubVa == img.exitStubVa, "exitStubVa exact");
		expect(plan.retryDelayMs == 5000U, "custom delayMs preserved");

		// Verify generated x86_64 instructions
		expect(plan.advRetry.replacement[13] == 0x95, "adv leaq -> %rdx");
		expect(plan.advRetry.replacement[20] == 0x02, "adv (%rdx)");
		expect(plan.advRetry.replacement[54] == (style ? 0x6A : 0x5A), "adv self -> 0x20(%rdx)");
		expect(plan.advRetry.replacement[56] == 0xBE, "adv movl $delay, %esi");
		expect(readLE32(plan.advRetry.replacement + 57) == 5000U, "adv delay imm32 == 5000");
		expect(plan.advRetry.replacement[61] == 0xE8, "adv callq after");
		const int32_t afterRel = static_cast<int32_t>(readLE32(plan.advRetry.replacement + 62));
		expect(plan.advRetry.vmAddr + 66ULL + static_cast<int64_t>(afterRel) == img.dispatchAfterVa,
		       "adv callq rel32 hits DispatchQueue::after");
		expect(plan.advRetry.replacement[66] == 0x0F && plan.advRetry.replacement[67] == 0x1F, "adv 4-byte NOP");

		expect(plan.usbExit.replacement[0] == 0x31 && plan.usbExit.replacement[1] == 0xFF, "usb xorl %edi,%edi");
		expect(plan.usbExit.replacement[2] == 0xE8, "usb callq _exit");
		const int32_t exitRel = static_cast<int32_t>(readLE32(plan.usbExit.replacement + 3));
		expect(plan.usbExit.vmAddr + 7ULL + static_cast<int64_t>(exitRel) == img.exitStubVa,
		       "usb callq rel32 hits _exit stub");

		// Apply patches to full buffer
		std::vector<uint8_t> patched = img.bytes;
		const btdfx::ApplyResult res = btdfx::applyPatchesToRange(
			0, patched.data(), patched.size(), plan, true, true
		);
		expect(res.appliedCount == 2 && res.appliedAdvRetry && res.appliedUsbExit && !res.expectedMismatch,
		       "applyPatchesToRange applies both");
		expect(memcmp(patched.data() + plan.advRetry.fileOffset, plan.advRetry.replacement,
		              plan.advRetry.length) == 0, "adv bytes written");
		expect(memcmp(patched.data() + plan.usbExit.fileOffset, plan.usbExit.replacement,
		              plan.usbExit.length) == 0, "usb bytes written");

		// Re-applying to already-patched buffer triggers expectedMismatch cleanly
		const btdfx::ApplyResult res2 = btdfx::applyPatchesToRange(
			0, patched.data(), patched.size(), plan, true, true
		);
		expect(res2.appliedCount == 0 && res2.expectedMismatch, "already-patched buffer rejected cleanly");
	}
}

void testFatWrappersAndCrossPageSplit() {
	std::vector<uint8_t> scratch(4096, 0); // Minimum scratch size forces multi-chunk streaming!

	// Place advRetry so its 70 bytes straddle a 4096-byte page boundary (0xFE0..0x1026 in slice)
	// and usbExit so its 11 bytes straddle a 4096-byte page boundary (0x1FF9..0x2004 in slice)!
	SynthOptions opt {};
	opt.advSiteOffsetInText = 0x0FE0 - 19; // site starts at text+0xFE0 = file 0x1FE0 (straddles 0x2000!)
	opt.usbLeaOffsetInText = 0x1FF9 - 14;  // store starts at text+0x1FF9 = file 0x2FF9 (straddles 0x3000!)
	SynthImage img = buildSyntheticBluetoothd(opt);

	std::vector<uint8_t> fat32 = wrapInFat32(img.bytes, 0x4000U);
	VecReader vr32 { &fat32 };
	btdfx::ReadCallbacks cb32 { readFromVec, &vr32, fat32.size() };
	btdfx::ResolvedPlan plan32 {};
	btdfx::ResolveOptions ropts { true, true, btdfx::kDefaultRetryDelayMs };
	expect(btdfx::resolveBluetoothdPlan(cb32, scratch.data(), scratch.size(), plan32, ropts),
	       "FAT-32 + 4KB streaming chunk-boundary resolve");
	expect(plan32.sliceOffset == 0x4000ULL, "FAT-32 sliceOffset");
	expect(plan32.advRetry.fileOffset == 0x4000ULL + img.advFileOff, "FAT-32 adv fileOffset");
	expect(plan32.usbExit.fileOffset == 0x4000ULL + img.usbFileOff, "FAT-32 usb fileOffset");

	// Patch page-by-page (4096 bytes at a time) across the split boundaries!
	std::vector<uint8_t> paged = fat32;
	size_t advHits = 0;
	size_t usbHits = 0;
	for (uint64_t off = 0; off < paged.size(); off += 4096) {
		const size_t len = (paged.size() - off) < 4096 ? static_cast<size_t>(paged.size() - off) : 4096;
		if (!btdfx::rangeOverlapsPlan(off, len, plan32, true, true))
			continue;
		const btdfx::ApplyResult r = btdfx::applyPatchesToRange(off, paged.data() + off, len, plan32, true, true);
		expect(!r.expectedMismatch, "no mismatch during cross-page patching");
		if (r.appliedAdvRetry) ++advHits;
		if (r.appliedUsbExit) ++usbHits;
	}
	expect(advHits == 2, "cross-page advRetry split across 2 pages");
	expect(usbHits == 2, "cross-page usbExit split across 2 pages");
	expect(memcmp(paged.data() + plan32.advRetry.fileOffset, plan32.advRetry.replacement,
	              plan32.advRetry.length) == 0, "cross-page advRetry bytes reassembled identically");
	expect(memcmp(paged.data() + plan32.usbExit.fileOffset, plan32.usbExit.replacement,
	              plan32.usbExit.length) == 0, "cross-page usbExit bytes reassembled identically");

	// FAT-64 check
	std::vector<uint8_t> fat64 = wrapInFat64(img.bytes, 0x4000ULL);
	VecReader vr64 { &fat64 };
	btdfx::ReadCallbacks cb64 { readFromVec, &vr64, fat64.size() };
	btdfx::ResolvedPlan plan64 {};
	expect(btdfx::resolveBluetoothdPlan(cb64, scratch.data(), scratch.size(), plan64, ropts), "FAT-64 resolve");
	expect(plan64.advRetry.fileOffset == plan32.advRetry.fileOffset, "FAT-64 matches FAT-32");
}

void testFailClosedGuards() {
	std::vector<uint8_t> scratch(65536, 0);
	btdfx::ResolveOptions both { true, true, 2000U };

	auto checkFail = [&](const SynthOptions &opt, const char *wantErr) {
		SynthImage img = buildSyntheticBluetoothd(opt);
		VecReader vr { &img.bytes };
		btdfx::ReadCallbacks cb { readFromVec, &vr, img.bytes.size() };
		btdfx::ResolvedPlan plan {};
		const bool ok = btdfx::resolveBluetoothdPlan(cb, scratch.data(), scratch.size(), plan, both);
		expect(!ok, wantErr);
		expect(plan.error != nullptr && strcmp(plan.error, wantErr) == 0, wantErr);
	};

	{
		SynthOptions o {}; o.duplicateAdv = true;
		checkFail(o, "adv-retry-ambiguous");
	}
	{
		SynthOptions o {}; o.duplicateUsb = true;
		checkFail(o, "usb-destroy-ambiguous");
	}
	{
		SynthOptions o {}; o.breakUnlock = true;
		checkFail(o, "stacklock-unlock-mismatch");
	}
	{
		SynthOptions o {}; o.breakDtor = true;
		checkFail(o, "stacklock-dtor-mismatch");
	}
	{
		SynthOptions o {}; o.breakAfterMul = true;
		checkFail(o, "dispatch-after-not-found");
	}
	{
		SynthOptions o {}; o.breakUsbGlobal = true;
		checkFail(o, "usb-destroy-not-found");
	}

	// Single-target modes and no-target rejection
	{
		SynthImage img = buildSyntheticBluetoothd({});
		VecReader vr { &img.bytes };
		btdfx::ReadCallbacks cb { readFromVec, &vr, img.bytes.size() };
		btdfx::ResolvedPlan plan {};

		expect(!btdfx::resolveBluetoothdPlan(cb, scratch.data(), scratch.size(), plan, { false, false, 2000U }),
		       "no-targets rejected");
		expect(btdfx::resolveBluetoothdPlan(cb, scratch.data(), scratch.size(), plan, { true, false, 2000U }),
		       "adv-only succeeds");
		expect(plan.advRetry.valid && !plan.usbExit.valid, "adv-only sets only advRetry");
		expect(btdfx::resolveBluetoothdPlan(cb, scratch.data(), scratch.size(), plan, { false, true, 2000U }),
		       "usb-only succeeds");
		expect(!plan.advRetry.valid && plan.usbExit.valid, "usb-only sets only usbExit");
		expect(!btdfx::resolveBluetoothdPlan(cb, scratch.data(), 1024, plan, both),
		       "tiny scratch rejected");
	}
}

void testRealBinaryIfPresent(const char *path, const char *label) {
	std::ifstream f(path, std::ios::binary | std::ios::ate);
	if (!f.is_open())
		return;
	const std::streamsize sz = f.tellg();
	if (sz <= 0)
		return;
	f.seekg(0, std::ios::beg);
	std::vector<uint8_t> data(static_cast<size_t>(sz));
	if (!f.read(reinterpret_cast<char *>(data.data()), sz))
		return;

	std::vector<uint8_t> scratch(65536, 0);
	VecReader vr { &data };
	btdfx::ReadCallbacks cb { readFromVec, &vr, data.size() };
	btdfx::ResolvedPlan plan {};
	const bool ok = btdfx::resolveBluetoothdPlan(cb, scratch.data(), scratch.size(), plan,
	                                             { true, true, btdfx::kDefaultRetryDelayMs });
	expect(ok, label);
	if (!ok) {
		fprintf(stderr, "  real binary %s failed with error=%s\n", label, plan.error ? plan.error : "null");
		return;
	}

	printf("LIVE BINARY OK [%s]: slice=0x%llx adv=0x%llx (vm 0x%llx, after 0x%llx) usb=0x%llx (vm 0x%llx, exit 0x%llx)\n",
	       label,
	       static_cast<unsigned long long>(plan.sliceOffset),
	       static_cast<unsigned long long>(plan.advRetry.fileOffset),
	       static_cast<unsigned long long>(plan.advRetry.vmAddr),
	       static_cast<unsigned long long>(plan.dispatchAfterVa),
	       static_cast<unsigned long long>(plan.usbExit.fileOffset),
	       static_cast<unsigned long long>(plan.usbExit.vmAddr),
	       static_cast<unsigned long long>(plan.exitStubVa));

	// Simulate page-level _cs_validate_page patching on the real binary's pages
	const uint64_t advPage = plan.advRetry.fileOffset & ~4095ULL;
	const uint64_t usbPage = plan.usbExit.fileOffset & ~4095ULL;
	std::vector<uint8_t> pageBuf(4096);
	memcpy(pageBuf.data(), data.data() + advPage, 4096);
	const btdfx::ApplyResult rAdv = btdfx::applyPatchesToRange(advPage, pageBuf.data(), 4096, plan, true, true);
	expect(rAdv.appliedAdvRetry && !rAdv.expectedMismatch, "real binary adv page patch");

	memcpy(pageBuf.data(), data.data() + usbPage, 4096);
	const btdfx::ApplyResult rUsb = btdfx::applyPatchesToRange(usbPage, pageBuf.data(), 4096, plan, true, true);
	expect(rUsb.appliedUsbExit && !rUsb.expectedMismatch, "real binary usb page patch");
}

} // namespace

int main() {
	testHelpers();
	testSyntheticTahoeAndMonterey();
	testFatWrappersAndCrossPageSplit();
	testFailClosedGuards();
	testRealBinaryIfPresent("/usr/sbin/bluetoothd", "host /usr/sbin/bluetoothd");
	testRealBinaryIfPresent("/Volumes/APPLE SSD SM1024F Media/usr/sbin/bluetoothd", "Monterey 12.7.6 bluetoothd");

	if (gFailures != 0) {
		fprintf(stderr, "BluetoothDaemonFixup policy tests FAILED (%d failures)\n", gFailures);
		return 1;
	}
	printf("All BluetoothDaemonFixup policy tests passed.\n");
	return 0;
}
