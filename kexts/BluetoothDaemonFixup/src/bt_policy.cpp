// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "bt_policy.hpp"

#include <string.h>

namespace btdfx {

namespace {

constexpr uint32_t kFatMagic = 0xCAFEBABEU;
constexpr uint32_t kFatMagic64 = 0xCAFEBABFU;
constexpr uint32_t kMhMagic64 = 0xFEEDFACFU;
constexpr uint32_t kCpuTypeX86_64 = 0x01000007U;
constexpr uint32_t kCpuSubtypeX86_64H = 8U;
constexpr uint32_t kCpuSubtypeMask = 0x00FFFFFFU;

constexpr uint32_t kLcSymtab = 0x2U;
constexpr uint32_t kLcDysymtab = 0xBU;
constexpr uint32_t kLcSegment64 = 0x19U;

constexpr uint32_t kMaxFatArchs = 16;
constexpr uint32_t kMaxLoadCommands = 512;
constexpr uint32_t kMaxSectionsPerSeg = 64;
constexpr uint32_t kMaxStubCount = 32768;

constexpr size_t kAdvAnchorPrefixLen = 19;
constexpr size_t kAdvTotalWindowLen = kAdvAnchorPrefixLen + kAdvRetryPatchLen; // 89 bytes
constexpr size_t kUsbBackContextLen = 9;
constexpr size_t kUsbForwardLen = 25;
constexpr uint32_t kMsToNsFactor = 1000000U; // 0x000F4240

struct SectionInfo {
	bool valid;
	uint64_t vmaddr;
	uint64_t size;
	uint64_t fileoff;
	uint32_t reserved1;
	uint32_t reserved2;
};

struct MachOInfo {
	SectionInfo text;
	SectionInfo stubs;
	SectionInfo cstring;
	bool hasSymtab;
	uint32_t symoff;
	uint32_t nsyms;
	uint32_t stroff;
	uint32_t strsize;
	bool hasDysymtab;
	uint32_t indirectsymoff;
	uint32_t nindirectsyms;
};

struct ResolvedStubs {
	uint64_t exitVa;
	uint64_t dispatchAsyncVa;
	uint64_t dispatchTimeVa;
	uint64_t dispatchAfterVa;
};

uint32_t loadBE32(const uint8_t *p) noexcept {
	return (static_cast<uint32_t>(p[0]) << 24) |
	       (static_cast<uint32_t>(p[1]) << 16) |
	       (static_cast<uint32_t>(p[2]) << 8) |
	       static_cast<uint32_t>(p[3]);
}

uint64_t loadBE64(const uint8_t *p) noexcept {
	return (static_cast<uint64_t>(loadBE32(p)) << 32) |
	       static_cast<uint64_t>(loadBE32(p + 4));
}

uint32_t loadLE32(const uint8_t *p) noexcept {
	return static_cast<uint32_t>(p[0]) |
	       (static_cast<uint32_t>(p[1]) << 8) |
	       (static_cast<uint32_t>(p[2]) << 16) |
	       (static_cast<uint32_t>(p[3]) << 24);
}

int32_t loadLE32Signed(const uint8_t *p) noexcept {
	const uint32_t raw = loadLE32(p);
	int32_t out = 0;
	memcpy(&out, &raw, sizeof(out));
	return out;
}

uint64_t loadLE64(const uint8_t *p) noexcept {
	return static_cast<uint64_t>(loadLE32(p)) |
	       (static_cast<uint64_t>(loadLE32(p + 4)) << 32);
}

void storeLE32(uint8_t *p, uint32_t v) noexcept {
	p[0] = static_cast<uint8_t>(v & 0xFFU);
	p[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
	p[2] = static_cast<uint8_t>((v >> 16) & 0xFFU);
	p[3] = static_cast<uint8_t>((v >> 24) & 0xFFU);
}

bool rangeFits(uint64_t offset, uint64_t size, uint64_t limit) noexcept {
	return offset <= limit && size <= (limit - offset);
}

bool addSignedOffset(uint64_t base, int32_t delta, uint64_t &out) noexcept {
	if (delta >= 0) {
		const uint64_t u = static_cast<uint64_t>(delta);
		if (base > UINT64_MAX - u)
			return false;
		out = base + u;
		return true;
	}
	const uint64_t mag = static_cast<uint64_t>(-static_cast<int64_t>(delta));
	if (base < mag)
		return false;
	out = base - mag;
	return true;
}

bool computeRel32(uint64_t nextRip, uint64_t targetVa, int32_t &outRel) noexcept {
	if (targetVa >= nextRip) {
		const uint64_t diff = targetVa - nextRip;
		if (diff > static_cast<uint64_t>(INT32_MAX))
			return false;
		outRel = static_cast<int32_t>(diff);
		return true;
	}
	const uint64_t diff = nextRip - targetVa;
	if (diff > static_cast<uint64_t>(INT32_MAX) + 1ULL)
		return false;
	outRel = static_cast<int32_t>(-static_cast<int64_t>(diff));
	return true;
}

bool readChecked(const ReadCallbacks &reader, uint64_t offset, void *dst, size_t size) noexcept {
	if (reader.read == nullptr || dst == nullptr)
		return false;
	if (!rangeFits(offset, static_cast<uint64_t>(size), reader.fileSize))
		return false;
	if (size == 0)
		return true;
	return reader.read(reader.ctx, offset, dst, size);
}

bool readSliceChecked(const ReadCallbacks &reader,
                      uint64_t sliceOffset, uint64_t sliceSize,
                      uint64_t relOffset, void *dst, size_t size) noexcept {
	if (!rangeFits(relOffset, static_cast<uint64_t>(size), sliceSize))
		return false;
	if (!rangeFits(sliceOffset, relOffset + static_cast<uint64_t>(size), reader.fileSize))
		return false;
	return readChecked(reader, sliceOffset + relOffset, dst, size);
}

bool nameEquals16(const uint8_t *field, const char *expected) noexcept {
	const size_t len = strlen(expected);
	if (len > 16)
		return false;
	if (memcmp(field, expected, len) != 0)
		return false;
	return len == 16 || field[len] == '\0';
}

bool locateX86_64Slice(const ReadCallbacks &reader, uint64_t &outOffset, uint64_t &outSize) noexcept {
	uint8_t header[8] {};
	if (!readChecked(reader, 0, header, sizeof(header)))
		return false;

	const uint32_t magicBE = loadBE32(header);
	const uint32_t magicLE = loadLE32(header);

	if (magicBE == kFatMagic || magicBE == kFatMagic64) {
		const bool is64 = (magicBE == kFatMagic64);
		const uint32_t nfat = loadBE32(header + 4);
		if (nfat == 0 || nfat > kMaxFatArchs)
			return false;

		const size_t entrySize = is64 ? 32 : 20;
		bool foundAny = false;
		uint64_t anyOffset = 0;
		uint64_t anySize = 0;

		for (uint32_t i = 0; i < nfat; ++i) {
			uint8_t entry[32] {};
			const uint64_t entryOff = 8ULL + static_cast<uint64_t>(i) * entrySize;
			if (!readChecked(reader, entryOff, entry, entrySize))
				return false;

			const uint32_t cputype = loadBE32(entry);
			const uint32_t cpusubtype = loadBE32(entry + 4) & kCpuSubtypeMask;
			const uint64_t sliceOff = is64 ? loadBE64(entry + 8) : static_cast<uint64_t>(loadBE32(entry + 8));
			const uint64_t sliceSz = is64 ? loadBE64(entry + 16) : static_cast<uint64_t>(loadBE32(entry + 12));

			if (cputype != kCpuTypeX86_64)
				continue;
			if (sliceSz < 32 || !rangeFits(sliceOff, sliceSz, reader.fileSize))
				return false;

			if (!foundAny) {
				foundAny = true;
				anyOffset = sliceOff;
				anySize = sliceSz;
			}
			if (cpusubtype != kCpuSubtypeX86_64H) {
				outOffset = sliceOff;
				outSize = sliceSz;
				return true;
			}
		}

		if (foundAny) {
			outOffset = anyOffset;
			outSize = anySize;
			return true;
		}
		return false;
	}

	if (magicLE == kMhMagic64) {
		const uint32_t cputype = loadLE32(header + 4);
		if (cputype != kCpuTypeX86_64 || reader.fileSize < 32)
			return false;
		outOffset = 0;
		outSize = reader.fileSize;
		return true;
	}

	return false;
}

bool parseMachOInfo(const ReadCallbacks &reader,
                    uint64_t sliceOffset, uint64_t sliceSize,
                    MachOInfo &info) noexcept {
	memset(&info, 0, sizeof(info));

	uint8_t mh[32] {};
	if (!readSliceChecked(reader, sliceOffset, sliceSize, 0, mh, sizeof(mh)))
		return false;

	if (loadLE32(mh) != kMhMagic64 || loadLE32(mh + 4) != kCpuTypeX86_64)
		return false;

	const uint32_t ncmds = loadLE32(mh + 16);
	const uint32_t sizeofcmds = loadLE32(mh + 20);
	if (ncmds == 0 || ncmds > kMaxLoadCommands || !rangeFits(32, sizeofcmds, sliceSize))
		return false;

	uint64_t cmdOff = 32;
	const uint64_t cmdsEnd = 32ULL + sizeofcmds;

	for (uint32_t i = 0; i < ncmds; ++i) {
		if (!rangeFits(cmdOff, 8, cmdsEnd))
			return false;
		uint8_t lcHdr[8] {};
		if (!readSliceChecked(reader, sliceOffset, sliceSize, cmdOff, lcHdr, sizeof(lcHdr)))
			return false;

		const uint32_t cmd = loadLE32(lcHdr);
		const uint32_t cmdsize = loadLE32(lcHdr + 4);
		if (cmdsize < 8 || !rangeFits(cmdOff, cmdsize, cmdsEnd))
			return false;

		if (cmd == kLcSegment64) {
			if (cmdsize < 72)
				return false;
			uint8_t segBuf[72] {};
			if (!readSliceChecked(reader, sliceOffset, sliceSize, cmdOff, segBuf, sizeof(segBuf)))
				return false;

			const uint32_t nsects = loadLE32(segBuf + 64);
			if (nsects > kMaxSectionsPerSeg)
				return false;
			if (72ULL + static_cast<uint64_t>(nsects) * 80ULL > cmdsize)
				return false;

			if (nameEquals16(segBuf + 8, "__TEXT")) {
				for (uint32_t s = 0; s < nsects; ++s) {
					uint8_t secBuf[80] {};
					const uint64_t secOff = cmdOff + 72ULL + static_cast<uint64_t>(s) * 80ULL;
					if (!readSliceChecked(reader, sliceOffset, sliceSize, secOff, secBuf, sizeof(secBuf)))
						return false;

					SectionInfo sec {};
					sec.vmaddr = loadLE64(secBuf + 32);
					sec.size = loadLE64(secBuf + 40);
					sec.fileoff = static_cast<uint64_t>(loadLE32(secBuf + 48));
					sec.reserved1 = loadLE32(secBuf + 68);
					sec.reserved2 = loadLE32(secBuf + 72);
					if (sec.size == 0 || !rangeFits(sec.fileoff, sec.size, sliceSize))
						continue;
					if (sec.vmaddr > UINT64_MAX - sec.size)
						continue;
					sec.valid = true;

					if (nameEquals16(secBuf, "__text")) {
						info.text = sec;
					} else if (nameEquals16(secBuf, "__stubs")) {
						info.stubs = sec;
					} else if (nameEquals16(secBuf, "__cstring")) {
						info.cstring = sec;
					}
				}
			}
		} else if (cmd == kLcSymtab) {
			if (cmdsize < 24)
				return false;
			uint8_t symBuf[24] {};
			if (!readSliceChecked(reader, sliceOffset, sliceSize, cmdOff, symBuf, sizeof(symBuf)))
				return false;
			info.symoff = loadLE32(symBuf + 8);
			info.nsyms = loadLE32(symBuf + 12);
			info.stroff = loadLE32(symBuf + 16);
			info.strsize = loadLE32(symBuf + 20);
			if (rangeFits(info.symoff, static_cast<uint64_t>(info.nsyms) * 16ULL, sliceSize) &&
			    rangeFits(info.stroff, info.strsize, sliceSize)) {
				info.hasSymtab = true;
			}
		} else if (cmd == kLcDysymtab) {
			if (cmdsize < 80)
				return false;
			uint8_t dysymBuf[80] {};
			if (!readSliceChecked(reader, sliceOffset, sliceSize, cmdOff, dysymBuf, sizeof(dysymBuf)))
				return false;
			info.indirectsymoff = loadLE32(dysymBuf + 56);
			info.nindirectsyms = loadLE32(dysymBuf + 60);
			if (rangeFits(info.indirectsymoff, static_cast<uint64_t>(info.nindirectsyms) * 4ULL, sliceSize)) {
				info.hasDysymtab = true;
			}
		}

		cmdOff += cmdsize;
	}

	return info.text.valid && info.stubs.valid && info.hasSymtab && info.hasDysymtab;
}

bool readTextBytesAtVm(const ReadCallbacks &reader,
                       uint64_t sliceOffset, uint64_t sliceSize,
                       const SectionInfo &text,
                       uint64_t vmAddr, void *dst, size_t size) noexcept {
	if (!text.valid || vmAddr < text.vmaddr)
		return false;
	const uint64_t rel = vmAddr - text.vmaddr;
	if (!rangeFits(rel, static_cast<uint64_t>(size), text.size))
		return false;
	return readSliceChecked(reader, sliceOffset, sliceSize, text.fileoff + rel, dst, size);
}

bool resolveRequiredStubs(const ReadCallbacks &reader,
                          uint64_t sliceOffset, uint64_t sliceSize,
                          const MachOInfo &info,
                          uint8_t *scratch, size_t scratchSize,
                          ResolvedStubs &outStubs) noexcept {
	memset(&outStubs, 0, sizeof(outStubs));
	if (!info.stubs.valid || !info.hasSymtab || !info.hasDysymtab)
		return false;

	const uint32_t stride = info.stubs.reserved2;
	if (stride < 6 || stride > 32)
		return false;

	const uint64_t stubCount64 = info.stubs.size / stride;
	if (stubCount64 == 0 || stubCount64 > kMaxStubCount)
		return false;
	const uint32_t stubCount = static_cast<uint32_t>(stubCount64);
	const uint32_t firstIndirect = info.stubs.reserved1;
	if (firstIndirect > info.nindirectsyms || stubCount > (info.nindirectsyms - firstIndirect))
		return false;

	// Read indirect symbol indices in chunks using scratch to avoid per-entry reads.
	const size_t maxIndicesPerChunk = scratchSize / 4;
	if (maxIndicesPerChunk == 0)
		return false;

	for (uint32_t base = 0; base < stubCount; ) {
		const uint32_t count = static_cast<uint32_t>(
			(stubCount - base) < maxIndicesPerChunk ? (stubCount - base) : maxIndicesPerChunk
		);
		const uint64_t indFileOff = static_cast<uint64_t>(info.indirectsymoff) +
		                            static_cast<uint64_t>(firstIndirect + base) * 4ULL;
		if (!readSliceChecked(reader, sliceOffset, sliceSize, indFileOff, scratch, static_cast<size_t>(count) * 4))
			return false;

		for (uint32_t j = 0; j < count; ++j) {
			const uint32_t stubIdx = base + j;
			const uint32_t symIdx = loadLE32(scratch + static_cast<size_t>(j) * 4);
			// Skip INDIRECT_SYMBOL_LOCAL / INDIRECT_SYMBOL_ABS and out-of-range entries.
			if (symIdx >= info.nsyms)
				continue;

			uint8_t nlistBuf[4] {};
			const uint64_t nlistOff = static_cast<uint64_t>(info.symoff) + static_cast<uint64_t>(symIdx) * 16ULL;
			if (!readSliceChecked(reader, sliceOffset, sliceSize, nlistOff, nlistBuf, sizeof(nlistBuf)))
				return false;

			const uint32_t strx = loadLE32(nlistBuf);
			if (strx == 0 || strx >= info.strsize)
				continue;

			char symName[32] {};
			const uint32_t avail = info.strsize - strx;
			const size_t toRead = avail < (sizeof(symName) - 1) ? avail : (sizeof(symName) - 1);
			if (!readSliceChecked(reader, sliceOffset, sliceSize,
			                      static_cast<uint64_t>(info.stroff) + strx, symName, toRead)) {
				return false;
			}
			symName[toRead] = '\0';

			uint64_t *slot = nullptr;
			if (strcmp(symName, "_exit") == 0) {
				slot = &outStubs.exitVa;
			} else if (strcmp(symName, "_dispatch_async") == 0) {
				slot = &outStubs.dispatchAsyncVa;
			} else if (strcmp(symName, "_dispatch_time") == 0) {
				slot = &outStubs.dispatchTimeVa;
			} else if (strcmp(symName, "_dispatch_after") == 0) {
				slot = &outStubs.dispatchAfterVa;
			}

			if (slot != nullptr && *slot == 0) {
				const uint64_t stubRel = static_cast<uint64_t>(stubIdx) * stride;
				uint8_t stubBytes[2] {};
				if (!readSliceChecked(reader, sliceOffset, sliceSize,
				                      info.stubs.fileoff + stubRel, stubBytes, sizeof(stubBytes))) {
					return false;
				}
				// x86_64 Mach-O stub: jmpq *disp32(%rip) (FF 25 ...)
				if (stubBytes[0] == 0xFF && stubBytes[1] == 0x25) {
					*slot = info.stubs.vmaddr + stubRel;
				}
			}
		}

		if (outStubs.exitVa != 0 &&
		    outStubs.dispatchAsyncVa != 0 &&
		    outStubs.dispatchTimeVa != 0 &&
		    outStubs.dispatchAfterVa != 0) {
			break;
		}
		base += count;
	}

	return true;
}

bool verifyStackLockUnlock(const ReadCallbacks &reader,
                           uint64_t sliceOffset, uint64_t sliceSize,
                           const SectionInfo &text,
                           uint64_t unlockVa) noexcept {
	uint8_t fn[16] {};
	if (!readTextBytesAtVm(reader, sliceOffset, sliceSize, text, unlockVa, fn, sizeof(fn)))
		return false;
	// pushq %rbp; movq %rsp, %rbp; movb $0x0, (%rdi)
	return fn[0] == 0x55 && fn[1] == 0x48 && fn[2] == 0x89 && fn[3] == 0xE5 &&
	       fn[4] == 0xC6 && fn[5] == 0x07 && fn[6] == 0x00;
}

bool verifyStackLockDtorNoopWhenZero(const ReadCallbacks &reader,
                                     uint64_t sliceOffset, uint64_t sliceSize,
                                     const SectionInfo &text,
                                     uint64_t dtorVa) noexcept {
	uint8_t fn[32] {};
	if (!readTextBytesAtVm(reader, sliceOffset, sliceSize, text, dtorVa, fn, sizeof(fn)))
		return false;
	// pushq %rbp; movq %rsp, %rbp
	if (fn[0] != 0x55 || fn[1] != 0x48 || fn[2] != 0x89 || fn[3] != 0xE5)
		return false;
	// Either:
	//   cmpb $0x1, (%rdi); jne +rel8 -> popq %rbp; retq
	// Or:
	//   cmpb $0x0, (%rdi); je  +rel8 -> popq %rbp; retq
	if (fn[4] != 0x80 || fn[5] != 0x3F)
		return false;
	const bool formCmp1Jne = (fn[6] == 0x01 && fn[7] == 0x75);
	const bool formCmp0Je = (fn[6] == 0x00 && fn[7] == 0x74);
	if (!formCmp1Jne && !formCmp0Je)
		return false;

	const int8_t rel8 = static_cast<int8_t>(fn[8]);
	if (rel8 <= 0)
		return false;
	const size_t retOff = 9U + static_cast<size_t>(rel8);
	if (retOff + 2 > sizeof(fn))
		return false;
	return fn[retOff] == 0x5D && fn[retOff + 1] == 0xC3;
}

bool fnBodyCallsTarget(const uint8_t *fn, size_t fnLen, uint64_t fnVa, uint64_t targetVa) noexcept {
	if (fnLen < 5)
		return false;
	for (size_t pos = 0; pos + 5 <= fnLen; ++pos) {
		if (fn[pos] != 0xE8)
			continue;
		uint64_t dest = 0;
		if (addSignedOffset(fnVa + pos + 5ULL, loadLE32Signed(fn + pos + 1), dest) && dest == targetVa)
			return true;
	}
	return false;
}

bool resolveDispatchAfterFromAsync(const ReadCallbacks &reader,
                                   uint64_t sliceOffset, uint64_t sliceSize,
                                   const SectionInfo &text,
                                   uint64_t asyncVa,
                                   const ResolvedStubs &stubs,
                                   uint8_t *scratch, size_t scratchSize,
                                   uint64_t &outAfterVa) noexcept {
	if (stubs.dispatchAsyncVa == 0 || stubs.dispatchTimeVa == 0 || stubs.dispatchAfterVa == 0)
		return false;
	if (scratch == nullptr || scratchSize < 1024)
		return false;

	uint8_t asyncFn[128] {};
	if (!readTextBytesAtVm(reader, sliceOffset, sliceSize, text, asyncVa, asyncFn, sizeof(asyncFn)))
		return false;
	if (asyncFn[0] != 0x55 || asyncFn[1] != 0x48 || asyncFn[2] != 0x89 || asyncFn[3] != 0xE5)
		return false;
	if (!fnBodyCallsTarget(asyncFn + 4, sizeof(asyncFn) - 4, asyncVa + 4ULL, stubs.dispatchAsyncVa))
		return false;

	// DispatchQueue::after is emitted immediately after DispatchQueue::async in the same TU.
	// Search [asyncVa + 0x40, asyncVa + 0x400] and verify the exact ms->ns multiply + stub calls.
	constexpr uint64_t kSearchStartDelta = 0x40;
	constexpr size_t kSearchBufLen = 1024;
	constexpr size_t kCandidateBodyLen = 96;

	if (asyncVa > UINT64_MAX - kSearchStartDelta)
		return false;
	const uint64_t winStartVa = asyncVa + kSearchStartDelta;
	if (winStartVa < text.vmaddr)
		return false;
	const uint64_t winRel = winStartVa - text.vmaddr;
	if (winRel >= text.size)
		return false;
	const uint64_t avail = text.size - winRel;
	const size_t readLen = avail < kSearchBufLen ? static_cast<size_t>(avail) : kSearchBufLen;
	if (readLen < kCandidateBodyLen)
		return false;

	if (!readSliceChecked(reader, sliceOffset, sliceSize, text.fileoff + winRel, scratch, readLen))
		return false;

	uint64_t foundVa = 0;
	size_t foundCount = 0;

	for (size_t off = 0; off + kCandidateBodyLen <= readLen; ++off) {
		const uint8_t *cand = scratch + off;
		if (cand[0] != 0x55 || cand[1] != 0x48 || cand[2] != 0x89 || cand[3] != 0xE5)
			continue;

		// Verify imulq $1000000, %rsi, %rXX: REX={0x48,0x4C}, op=0x69, mod=11 & rm=6(%rsi), imm32=0x000F4240
		bool hasMsMul = false;
		for (size_t k = 4; k + 7 <= 40; ++k) {
			if ((cand[k] == 0x48 || cand[k] == 0x4C) &&
			    cand[k + 1] == 0x69 &&
			    (cand[k + 2] & 0xC7U) == 0xC6U &&
			    loadLE32(cand + k + 3) == kMsToNsFactor) {
				hasMsMul = true;
				break;
			}
		}
		if (!hasMsMul)
			continue;

		const uint64_t candVa = winStartVa + off;
		if (!fnBodyCallsTarget(cand + 4, kCandidateBodyLen - 4, candVa + 4ULL, stubs.dispatchTimeVa))
			continue;
		if (!fnBodyCallsTarget(cand + 4, kCandidateBodyLen - 4, candVa + 4ULL, stubs.dispatchAfterVa))
			continue;

		foundVa = candVa;
		++foundCount;
	}

	if (foundCount != 1)
		return false;
	outAfterVa = foundVa;
	return true;
}

bool matchAdvRetryAnchor(const uint8_t *p, uint8_t &outSelfReg) noexcept {
	// [-19..-14): movl $0x1, %edi (BF 01 00 00 00)
	if (p[0] != 0xBF || p[1] != 0x01 || p[2] != 0x00 || p[3] != 0x00 || p[4] != 0x00)
		return false;
	// [-14..-9): callq LE_StopAdvertising
	if (p[5] != 0xE8)
		return false;
	// [-9..-5): leaq disp8(%rbp), %rdi
	if (p[10] != 0x48 || p[11] != 0x8D || p[12] != 0x7D)
		return false;
	const uint8_t lockDisp8 = p[13];
	// [-5..0): callq StackLock::unlock
	if (p[14] != 0xE8)
		return false;

	const uint8_t *s = p + kAdvAnchorPrefixLen;
	// [+0..+4): movq disp8(%self), %rdi (REX=0x48|0x49, op=0x8B, mod=01 reg=7(%rdi) rm!=4)
	if ((s[0] != 0x48 && s[0] != 0x49) || s[1] != 0x8B || (s[2] & 0xF8U) != 0x78U || s[2] == 0x7C)
		return false;
	const uint8_t selfReg = static_cast<uint8_t>(((s[0] & 1U) << 3) | (s[2] & 7U));

	// [+4..+11): movq _NSConcreteStackBlock(%rip), %rax
	if (s[4] != 0x48 || s[5] != 0x8B || s[6] != 0x05)
		return false;
	// [+11..+18): leaq disp32(%rbp), %rsi
	if (s[11] != 0x48 || s[12] != 0x8D || s[13] != 0xB5)
		return false;
	// [+18..+21): movq %rax, (%rsi)
	if (s[18] != 0x48 || s[19] != 0x89 || s[20] != 0x06)
		return false;
	// [+21..+26): movl $0xc0000000, %eax
	if (s[21] != 0xB8 || s[22] != 0x00 || s[23] != 0x00 || s[24] != 0x00 || s[25] != 0xC0)
		return false;
	// [+26..+30): movq %rax, 0x8(%rsi)
	if (s[26] != 0x48 || s[27] != 0x89 || s[28] != 0x46 || s[29] != 0x08)
		return false;
	// [+30..+37): leaq invoke(%rip), %rax
	if (s[30] != 0x48 || s[31] != 0x8D || s[32] != 0x05)
		return false;
	// [+37..+41): movq %rax, 0x10(%rsi)
	if (s[37] != 0x48 || s[38] != 0x89 || s[39] != 0x46 || s[40] != 0x10)
		return false;
	// [+41..+48): leaq descriptor(%rip), %rax
	if (s[41] != 0x48 || s[42] != 0x8D || s[43] != 0x05)
		return false;
	// [+48..+52): movq %rax, 0x18(%rsi)
	if (s[48] != 0x48 || s[49] != 0x89 || s[50] != 0x46 || s[51] != 0x18)
		return false;
	// [+52..+56): movq %self, 0x20(%rsi)
	const uint8_t wantRex = (selfReg >= 8) ? 0x4C : 0x48;
	const uint8_t wantModRm = static_cast<uint8_t>(0x46U | ((selfReg & 7U) << 3));
	if (s[52] != wantRex || s[53] != 0x89 || s[54] != wantModRm || s[55] != 0x20)
		return false;
	// [+56..+61): callq DispatchQueue::async
	if (s[56] != 0xE8)
		return false;
	// [+61..+65): leaq <same lockDisp8>(%rbp), %rdi
	if (s[61] != 0x48 || s[62] != 0x8D || s[63] != 0x7D || s[64] != lockDisp8)
		return false;
	// [+65..+70): callq StackLock::~StackLock
	if (s[65] != 0xE8)
		return false;

	outSelfReg = selfReg;
	return true;
}

bool findExactCStringVm(const ReadCallbacks &reader,
                        uint64_t sliceOffset, uint64_t sliceSize,
                        const SectionInfo &cstring,
                        const char *needle,
                        uint8_t *scratch, size_t scratchSize,
                        uint64_t &outVa) noexcept {
	if (!cstring.valid || needle == nullptr)
		return false;
	const size_t needleLen = strlen(needle);
	if (needleLen == 0 || needleLen + 1 >= scratchSize)
		return false;

	const size_t overlap = needleLen + 2;
	const size_t stepMax = scratchSize - overlap;
	if (stepMax == 0)
		return false;

	uint64_t matchedVa = 0;
	size_t matchCount = 0;

	for (uint64_t pos = 0; pos < cstring.size; ) {
		const uint64_t remaining = cstring.size - pos;
		const size_t toRead = remaining < scratchSize ? static_cast<size_t>(remaining) : scratchSize;
		if (!readSliceChecked(reader, sliceOffset, sliceSize, cstring.fileoff + pos, scratch, toRead))
			return false;

		const size_t scanLimit = (pos + toRead < cstring.size) ? stepMax : toRead;
		for (size_t i = 0; i < scanLimit && i + needleLen < toRead; ++i) {
			if (scratch[i] != static_cast<uint8_t>(needle[0]))
				continue;
			// Must begin at start of __cstring or immediately after a NUL terminator.
			if (pos + i > 0) {
				if (i == 0) {
					uint8_t prevByte = 1;
					if (!readSliceChecked(reader, sliceOffset, sliceSize,
					                      cstring.fileoff + pos - 1ULL, &prevByte, 1)) {
						return false;
					}
					if (prevByte != 0)
						continue;
				} else if (scratch[i - 1] != 0) {
					continue;
				}
			}
			if (scratch[i + needleLen] == 0 && memcmp(scratch + i, needle, needleLen) == 0) {
				matchedVa = cstring.vmaddr + pos + i;
				++matchCount;
			}
		}

		if (pos + toRead >= cstring.size)
			break;
		pos += stepMax;
	}

	if (matchCount != 1)
		return false;
	outVa = matchedVa;
	return true;
}

bool resolveTextSites(const ReadCallbacks &reader,
                      uint64_t sliceOffset, uint64_t sliceSize,
                      const MachOInfo &info,
                      const ResolvedStubs &stubs,
                      uint64_t activeStrVa,
                      uint8_t *scratch, size_t scratchSize,
                      const ResolveOptions &opts,
                      ResolvedPlan &outPlan) noexcept {
	constexpr size_t kBackPad = 16;
	constexpr size_t kFwdPad = 112;
	if (scratchSize <= kBackPad + kFwdPad)
		return false;
	const size_t stepMax = scratchSize - kBackPad - kFwdPad;

	struct AdvCandidate {
		bool found;
		uint64_t siteRel;
		uint64_t siteVa;
		uint64_t unlockVa;
		uint64_t asyncVa;
		uint64_t dtorVa;
		uint8_t rawSite[kAdvRetryPatchLen];
	};
	AdvCandidate adv {};
	size_t advMatchCount = 0;

	struct UsbCandidate {
		bool found;
		uint64_t storeRel;
		uint64_t storeVa;
		uint8_t rawStore[kUsbExitPatchLen];
	};
	UsbCandidate usb {};
	size_t usbMatchCount = 0;

	for (uint64_t pos = 0; pos < info.text.size; ) {
		const uint64_t remaining = info.text.size - pos;
		const size_t toRead = remaining < scratchSize ? static_cast<size_t>(remaining) : scratchSize;
		if (!readSliceChecked(reader, sliceOffset, sliceSize, info.text.fileoff + pos, scratch, toRead))
			return false;

		const size_t scanStart = (pos == 0) ? 0 : kBackPad;
		const size_t scanLimit = (pos + toRead < info.text.size) ? (kBackPad + stepMax) : toRead;

		for (size_t i = scanStart; i < scanLimit; ++i) {
			if (opts.patchAdvRetry && scratch[i] == 0xBF && i + kAdvTotalWindowLen <= toRead) {
				uint8_t selfReg = 0;
				if (matchAdvRetryAnchor(scratch + i, selfReg)) {
					const uint64_t anchorVa = info.text.vmaddr + pos + i;
					const uint64_t siteRel = pos + i + kAdvAnchorPrefixLen;
					const uint64_t siteVa = anchorVa + kAdvAnchorPrefixLen;
					uint64_t unlockVa = 0;
					uint64_t asyncVa = 0;
					uint64_t dtorVa = 0;
					const uint8_t *s = scratch + i + kAdvAnchorPrefixLen;
					if (addSignedOffset(siteVa, loadLE32Signed(scratch + i + 15), unlockVa) &&
					    addSignedOffset(siteVa + 61ULL, loadLE32Signed(s + 57), asyncVa) &&
					    addSignedOffset(siteVa + 70ULL, loadLE32Signed(s + 66), dtorVa)) {
						adv.found = true;
						adv.siteRel = siteRel;
						adv.siteVa = siteVa;
						adv.unlockVa = unlockVa;
						adv.asyncVa = asyncVa;
						adv.dtorVa = dtorVa;
						memcpy(adv.rawSite, s, kAdvRetryPatchLen);
						++advMatchCount;
					}
				}
			}

			if (opts.patchUsbExit && activeStrVa != 0 &&
			    scratch[i] == 0x48 &&
			    i >= kUsbBackContextLen &&
			    i + kUsbForwardLen <= toRead &&
			    scratch[i + 1] == 0x8D && scratch[i + 2] == 0x3D) {
				const uint64_t leaVa = info.text.vmaddr + pos + i;
				uint64_t strTargetVa = 0;
				if (addSignedOffset(leaVa + 7ULL, loadLE32Signed(scratch + i + 3), strTargetVa) &&
				    strTargetVa == activeStrVa) {
					const uint8_t *p = scratch + i;
					// Verify preceding: cmpq global(%rip), %reg (or %reg, global(%rip)); jne +0x19
					const bool cmpOk = ((p[-9] & 0xFBU) == 0x48U) &&
					                   (p[-8] == 0x39 || p[-8] == 0x3B) &&
					                   ((p[-7] & 0xC7U) == 0x05U) &&
					                   p[-2] == 0x75 && p[-1] == 0x19;
					// Verify body: xorl %eax,%eax; callq OI_Printf; movq $0x0, global(%rip)
					const bool bodyOk = p[7] == 0x31 && p[8] == 0xC0 &&
					                    p[9] == 0xE8 &&
					                    p[14] == 0x48 && p[15] == 0xC7 && p[16] == 0x05 &&
					                    p[21] == 0x00 && p[22] == 0x00 && p[23] == 0x00 && p[24] == 0x00;
					if (cmpOk && bodyOk) {
						uint64_t cmpGlobalVa = 0;
						uint64_t storeGlobalVa = 0;
						if (addSignedOffset(leaVa - 2ULL, loadLE32Signed(p - 6), cmpGlobalVa) &&
						    addSignedOffset(leaVa + 25ULL, loadLE32Signed(p + 17), storeGlobalVa) &&
						    cmpGlobalVa == storeGlobalVa) {
							usb.found = true;
							usb.storeRel = pos + i + 14ULL;
							usb.storeVa = leaVa + 14ULL;
							memcpy(usb.rawStore, p + 14, kUsbExitPatchLen);
							++usbMatchCount;
						}
					}
				}
			}
		}

		if (pos + toRead >= info.text.size)
			break;
		pos += stepMax;
	}

	if (opts.patchAdvRetry) {
		if (advMatchCount == 0 || !adv.found) {
			outPlan.error = "adv-retry-not-found";
			return false;
		}
		if (advMatchCount != 1) {
			outPlan.error = "adv-retry-ambiguous";
			return false;
		}
		if (!verifyStackLockUnlock(reader, sliceOffset, sliceSize, info.text, adv.unlockVa)) {
			outPlan.error = "stacklock-unlock-mismatch";
			return false;
		}
		if (!verifyStackLockDtorNoopWhenZero(reader, sliceOffset, sliceSize, info.text, adv.dtorVa)) {
			outPlan.error = "stacklock-dtor-mismatch";
			return false;
		}
		uint64_t afterVa = 0;
		if (!resolveDispatchAfterFromAsync(reader, sliceOffset, sliceSize, info.text,
		                                   adv.asyncVa, stubs, scratch, scratchSize, afterVa)) {
			outPlan.error = "dispatch-after-not-found";
			return false;
		}

		int32_t afterRel32 = 0;
		if (!computeRel32(adv.siteVa + 66ULL, afterVa, afterRel32)) {
			outPlan.error = "dispatch-after-range";
			return false;
		}

		PatchSite &site = outPlan.advRetry;
		site.fileOffset = sliceOffset + info.text.fileoff + adv.siteRel;
		site.vmAddr = adv.siteVa;
		site.length = static_cast<uint8_t>(kAdvRetryPatchLen);
		memcpy(site.expected, adv.rawSite, kAdvRetryPatchLen);
		memcpy(site.replacement, adv.rawSite, kAdvRetryPatchLen);

		// Redirect stack-block pointer from %rsi -> %rdx so %esi can carry delayMs.
		site.replacement[13] = 0x95; // leaq disp32(%rbp), %rdx
		site.replacement[20] = 0x02; // movq %rax, (%rdx)
		site.replacement[28] = 0x42; // movq %rax, 0x8(%rdx)
		site.replacement[39] = 0x42; // movq %rax, 0x10(%rdx)
		site.replacement[50] = 0x42; // movq %rax, 0x18(%rdx)
		site.replacement[54] = static_cast<uint8_t>((site.replacement[54] & ~0x07U) | 0x02U); // movq %self, 0x20(%rdx)

		// [+56..+61): movl $retryDelayMs, %esi
		site.replacement[56] = 0xBE;
		storeLE32(site.replacement + 57, outPlan.retryDelayMs);

		// [+61..+66): callq DispatchQueue::after
		site.replacement[61] = 0xE8;
		storeLE32(site.replacement + 62, static_cast<uint32_t>(afterRel32));

		// [+66..+70): 4-byte NOP padding over dead StackLock::~StackLock() check
		site.replacement[66] = 0x0F;
		site.replacement[67] = 0x1F;
		site.replacement[68] = 0x40;
		site.replacement[69] = 0x00;

		site.valid = true;
		outPlan.dispatchAsyncVa = adv.asyncVa;
		outPlan.dispatchAfterVa = afterVa;
	}

	if (opts.patchUsbExit) {
		if (stubs.exitVa == 0) {
			outPlan.error = "exit-stub-not-found";
			return false;
		}
		if (activeStrVa == 0 || usbMatchCount == 0 || !usb.found) {
			outPlan.error = "usb-destroy-not-found";
			return false;
		}
		if (usbMatchCount != 1) {
			outPlan.error = "usb-destroy-ambiguous";
			return false;
		}

		int32_t exitRel32 = 0;
		if (!computeRel32(usb.storeVa + 7ULL, stubs.exitVa, exitRel32)) {
			outPlan.error = "exit-stub-range";
			return false;
		}

		PatchSite &site = outPlan.usbExit;
		site.fileOffset = sliceOffset + info.text.fileoff + usb.storeRel;
		site.vmAddr = usb.storeVa;
		site.length = static_cast<uint8_t>(kUsbExitPatchLen);
		memcpy(site.expected, usb.rawStore, kUsbExitPatchLen);

		// Replace `movq $0x0, global_usb_transport(%rip)` with `xorl %edi,%edi; callq _exit; nopl 0(%rax)`
		site.replacement[0] = 0x31;
		site.replacement[1] = 0xFF;
		site.replacement[2] = 0xE8;
		storeLE32(site.replacement + 3, static_cast<uint32_t>(exitRel32));
		site.replacement[7] = 0x0F;
		site.replacement[8] = 0x1F;
		site.replacement[9] = 0x40;
		site.replacement[10] = 0x00;

		site.valid = true;
		outPlan.exitStubVa = stubs.exitVa;
	}

	return true;
}

bool siteOverlapsRange(const PatchSite &site, uint64_t rangeStart, uint64_t rangeEnd) noexcept {
	if (!site.valid || site.length == 0 || site.length > kMaxPatchBytes)
		return false;
	if (site.fileOffset > UINT64_MAX - site.length)
		return false;
	const uint64_t siteStart = site.fileOffset;
	const uint64_t siteEnd = siteStart + site.length;
	return siteStart < rangeEnd && siteEnd > rangeStart;
}

bool applySingleSite(uint64_t rangeStart, uint64_t rangeEnd,
                     uint8_t *buffer, const PatchSite &site,
                     bool &expectedMismatch) noexcept {
	if (!siteOverlapsRange(site, rangeStart, rangeEnd))
		return false;

	const uint64_t siteStart = site.fileOffset;
	const uint64_t siteEnd = siteStart + site.length;
	const uint64_t ovStart = siteStart > rangeStart ? siteStart : rangeStart;
	const uint64_t ovEnd = siteEnd < rangeEnd ? siteEnd : rangeEnd;
	const size_t ovLen = static_cast<size_t>(ovEnd - ovStart);
	const size_t siteOff = static_cast<size_t>(ovStart - siteStart);
	const size_t bufOff = static_cast<size_t>(ovStart - rangeStart);

	if (memcmp(buffer + bufOff, site.expected + siteOff, ovLen) != 0) {
		expectedMismatch = true;
		return false;
	}

	memcpy(buffer + bufOff, site.replacement + siteOff, ovLen);
	return true;
}

} // namespace

bool isBluetoothdPath(const char *path) noexcept {
	return path != nullptr && strcmp(path, kBluetoothdPath) == 0;
}

bool isBluetoothdBasename(const char *name) noexcept {
	return name != nullptr && strcmp(name, kBluetoothdBasename) == 0;
}

uint32_t clampRetryDelayMs(uint32_t rawMs) noexcept {
	if (rawMs < kMinRetryDelayMs)
		return kMinRetryDelayMs;
	if (rawMs > kMaxRetryDelayMs)
		return kMaxRetryDelayMs;
	return rawMs;
}

const char *selectHostModel(const char *dtModel, const char *liluModel) noexcept {
	if (dtModel != nullptr && dtModel[0] != '\0')
		return dtModel;
	if (liluModel != nullptr && liluModel[0] != '\0')
		return liluModel;
	return "";
}

bool isKnownUsbBluetoothMacModel(const char *model) noexcept {
	if (model == nullptr || model[0] == '\0')
		return false;

	struct FamilyRange {
		const char *prefix;
		uint32_t minMajor;
		uint32_t maxMajor;
	};
	// Intel Macs with built-in USB Bluetooth HCI controllers (bm3_usb).
	// Excludes UART/T2 models (MacBook8-10, MacBookAir8-9, MacBookPro13-16,
	// Macmini8, iMac20, iMacPro1, MacPro7) and Apple Silicon PCIe models.
	static constexpr FamilyRange kUsbBtFamilies[] = {
		{ "MacBookPro", 1, 12 },
		{ "MacBookAir", 1, 7 },
		{ "MacBook",    1, 7 },
		{ "Macmini",    1, 7 },
		{ "iMac",       4, 19 },
		{ "MacPro",     1, 6 },
	};

	for (const FamilyRange &fam : kUsbBtFamilies) {
		const size_t prefixLen = strlen(fam.prefix);
		if (strncmp(model, fam.prefix, prefixLen) != 0)
			continue;

		const char *p = model + prefixLen;
		if (*p < '0' || *p > '9')
			return false;

		uint32_t major = 0;
		while (*p >= '0' && *p <= '9') {
			if (major > 10000U)
				return false;
			major = major * 10U + static_cast<uint32_t>(*p - '0');
			++p;
		}
		if (*p != ',')
			return false;
		++p;
		if (*p < '0' || *p > '9')
			return false;
		while (*p >= '0' && *p <= '9')
			++p;
		if (*p != '\0')
			return false;

		return major >= fam.minMajor && major <= fam.maxMajor;
	}

	return false;
}

bool isBluetoothUsbDevice(uint16_t vendorId,
                          uint16_t productId,
                          uint8_t deviceClass,
                          uint8_t deviceSubClass,
                          uint8_t deviceProtocol) noexcept {
	// Exclude non-Bluetooth USB devices explicitly ignored by bluetoothd bm3_usb.
	if (vendorId == 0x05ACU && productId == 0x110AU)
		return false; // Apple USB-C to 3.5mm Headphone Jack Adapter
	if (vendorId == 0x0451U && productId == 0x3410U)
		return false; // Texas Instruments USB device

	// Standard USB-IF Wireless Controller / RF Controller / Bluetooth Programming Interface.
	if (deviceClass == 0xE0U && deviceSubClass == 0x01U && deviceProtocol == 0x01U)
		return true;

	// Apple and Broadcom internal USB Bluetooth controllers use Vendor-Specific class 0xFF
	// with Bluetooth subclass/protocol (0x01/0x01).
	if (deviceClass == 0xFFU && deviceSubClass == 0x01U && deviceProtocol == 0x01U &&
	    (vendorId == 0x05ACU || vendorId == 0x0A5CU)) {
		return true;
	}

	// USB-IF IAD composite dongles explicitly supported by bluetoothd bm3_usb
	// (never matches Apple 0x05AC IAD devices such as T1/T2 iBridge).
	if (deviceClass == 0xEFU && deviceSubClass == 0x02U && deviceProtocol == 0x01U) {
		if (vendorId == 0x0A12U || vendorId == 0x0A5CU)
			return true;
		if (vendorId == 0x0B05U && productId == 0x190EU)
			return true;
		if (vendorId == 0x0E8DU && productId == 0x7922U)
			return true;
		if (vendorId == 0x13D3U && productId == 0x3568U)
			return true;
		if (vendorId == 0x0489U &&
		    (productId == 0xE0D8U || productId == 0xE0E0U ||
		     productId == 0xE0F1U || productId == 0xE0F2U || productId == 0xE0F6U)) {
			return true;
		}
	}

	return false;
}

bool shouldPatchForHardware(bool knownUsbBtMac,
                            int32_t usbBtDeviceCount,
                            bool usbBtEverDetected,
                            bool forcePatch) noexcept {
	return forcePatch || knownUsbBtMac || usbBtEverDetected || usbBtDeviceCount > 0;
}

bool rangeOverlapsPlan(uint64_t rangeFileOffset,
                       size_t rangeSize,
                       const ResolvedPlan &plan,
                       bool patchAdvRetry,
                       bool patchUsbExit) noexcept {
	if (rangeSize == 0 || rangeFileOffset > UINT64_MAX - rangeSize)
		return false;
	const uint64_t rangeEnd = rangeFileOffset + rangeSize;
	if (patchAdvRetry && siteOverlapsRange(plan.advRetry, rangeFileOffset, rangeEnd))
		return true;
	if (patchUsbExit && siteOverlapsRange(plan.usbExit, rangeFileOffset, rangeEnd))
		return true;
	return false;
}

bool resolveBluetoothdPlan(const ReadCallbacks &reader,
                           uint8_t *scratch,
                           size_t scratchSize,
                           ResolvedPlan &outPlan,
                           const ResolveOptions &opts) noexcept {
	memset(&outPlan, 0, sizeof(outPlan));
	outPlan.retryDelayMs = clampRetryDelayMs(opts.retryDelayMs == 0 ? kDefaultRetryDelayMs : opts.retryDelayMs);

	if (!opts.patchAdvRetry && !opts.patchUsbExit) {
		outPlan.error = "no-targets";
		return false;
	}
	if (scratch == nullptr || scratchSize < kMinScratchSize) {
		outPlan.error = "scratch-too-small";
		return false;
	}

	uint64_t sliceOffset = 0;
	uint64_t sliceSize = 0;
	if (!locateX86_64Slice(reader, sliceOffset, sliceSize)) {
		outPlan.error = "slice-not-found";
		return false;
	}
	outPlan.sliceOffset = sliceOffset;
	outPlan.sliceSize = sliceSize;

	MachOInfo info {};
	if (!parseMachOInfo(reader, sliceOffset, sliceSize, info)) {
		outPlan.error = "macho-parse-failed";
		return false;
	}

	ResolvedStubs stubs {};
	if (!resolveRequiredStubs(reader, sliceOffset, sliceSize, info, scratch, scratchSize, stubs)) {
		outPlan.error = "stubs-parse-failed";
		return false;
	}

	uint64_t activeStrVa = 0;
	if (opts.patchUsbExit) {
		if (!findExactCStringVm(reader, sliceOffset, sliceSize, info.cstring,
		                        kActiveDeviceDestroyString, scratch, scratchSize, activeStrVa)) {
			outPlan.error = "active-str-not-found";
			return false;
		}
	}

	if (!resolveTextSites(reader, sliceOffset, sliceSize, info, stubs, activeStrVa,
	                      scratch, scratchSize, opts, outPlan)) {
		return false;
	}

	outPlan.error = "ok";
	return true;
}

ApplyResult applyPatchesToRange(uint64_t rangeFileOffset,
                                uint8_t *buffer,
                                size_t bufferSize,
                                const ResolvedPlan &plan,
                                bool patchAdvRetry,
                                bool patchUsbExit) noexcept {
	ApplyResult result { 0, false, false, false };
	if (buffer == nullptr || bufferSize == 0)
		return result;
	if (rangeFileOffset > UINT64_MAX - bufferSize)
		return result;

	const uint64_t rangeStart = rangeFileOffset;
	const uint64_t rangeEnd = rangeStart + bufferSize;

	if (patchAdvRetry && applySingleSite(rangeStart, rangeEnd, buffer, plan.advRetry, result.expectedMismatch)) {
		result.appliedAdvRetry = true;
		++result.appliedCount;
	}
	if (patchUsbExit && applySingleSite(rangeStart, rangeEnd, buffer, plan.usbExit, result.expectedMismatch)) {
		result.appliedUsbExit = true;
		++result.appliedCount;
	}

	return result;
}

} // namespace btdfx
