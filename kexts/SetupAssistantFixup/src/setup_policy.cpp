// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "setup_policy.hpp"

#include <string.h>

namespace setupfixup {

namespace {

constexpr uint32_t kFatMagic = 0xCAFEBABEU;
constexpr uint32_t kFatMagic64 = 0xCAFEBABFU;
constexpr uint32_t kMhMagic64 = 0xFEEDFACFU;
constexpr uint32_t kCpuTypeX86_64 = 0x01000007U;
constexpr uint32_t kCpuSubtypeX86_64H = 8U;
constexpr uint32_t kCpuSubtypeMask = 0x00FFFFFFU;

constexpr uint32_t kLcSegment64 = 0x19U;
constexpr uint32_t kLcDyldChainedFixups = 0x80000034U;
constexpr uint16_t kChainedPtr64 = 2U;
constexpr uint16_t kChainedPtr64Offset = 6U;

constexpr uint32_t kMethodListIsRelative = 0x80000000U;
constexpr uint32_t kMethodListDirectSelectors = 0x40000000U;

constexpr size_t kMaxSegments = 16;
constexpr uint32_t kMaxFatArchs = 16;
constexpr uint32_t kMaxLoadCommands = 512;
constexpr uint32_t kMaxSectionsPerSeg = 64;
constexpr uint32_t kMaxObjcClasses = 4096;
constexpr uint32_t kMaxObjcMethods = 4096;
constexpr size_t kMaxSymbolNameLen = 64;

struct SegmentRecord {
	uint64_t vmaddr;
	uint64_t vmsize;
	uint64_t fileoff;
	uint64_t filesize;
};

struct SegmentTable {
	SegmentRecord entries[kMaxSegments];
	size_t count;
	uint64_t textVmAddr;
	bool hasTextSegment;
	uint64_t textSecStart;
	uint64_t textSecEnd;
	bool hasTextSection;
	uint64_t classListOff;
	uint64_t classListSize;
	bool hasClassList;
	bool hasChainedFixups;
	uint16_t chainedPtrFormat;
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

uint16_t loadLE16(const uint8_t *p) noexcept {
	return static_cast<uint16_t>(
		static_cast<uint16_t>(p[0]) |
		(static_cast<uint16_t>(p[1]) << 8)
	);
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
		bool foundGeneric = false;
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
				foundGeneric = true;
				break;
			}
		}

		if (foundGeneric)
			return true;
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

void inspectChainedFixupsFormat(const ReadCallbacks &reader,
                                uint64_t sliceOffset, uint64_t sliceSize,
                                uint32_t dataOff, uint32_t dataSize,
                                SegmentTable &table) noexcept {
	if (dataSize < 28 || !rangeFits(dataOff, dataSize, sliceSize))
		return;

	uint8_t fixupHdr[28] {};
	if (!readSliceChecked(reader, sliceOffset, sliceSize, dataOff, fixupHdr, sizeof(fixupHdr)))
		return;

	const uint32_t startsOffset = loadLE32(fixupHdr + 4);
	if (startsOffset > dataSize || (dataSize - startsOffset) < 4)
		return;

	uint8_t segCountBuf[4] {};
	const uint64_t startsBase = static_cast<uint64_t>(dataOff) + startsOffset;
	if (!readSliceChecked(reader, sliceOffset, sliceSize, startsBase, segCountBuf, sizeof(segCountBuf)))
		return;

	const uint32_t segCount = loadLE32(segCountBuf);
	if (segCount == 0 || segCount > 32U)
		return;

	for (uint32_t i = 0; i < segCount; ++i) {
		const uint64_t segOffField = static_cast<uint64_t>(startsOffset) + 4ULL + static_cast<uint64_t>(i) * 4ULL;
		if (!rangeFits(segOffField, 4, dataSize))
			break;
		uint8_t segRelBuf[4] {};
		if (!readSliceChecked(reader, sliceOffset, sliceSize, static_cast<uint64_t>(dataOff) + segOffField,
		                      segRelBuf, sizeof(segRelBuf)))
			break;
		const uint32_t segInfoRel = loadLE32(segRelBuf);
		if (segInfoRel == 0)
			continue;
		const uint64_t segInfoAbsInData = static_cast<uint64_t>(startsOffset) + segInfoRel;
		if (!rangeFits(segInfoAbsInData, 24, dataSize))
			continue;
		uint8_t segInfo[24] {};
		if (!readSliceChecked(reader, sliceOffset, sliceSize, static_cast<uint64_t>(dataOff) + segInfoAbsInData,
		                      segInfo, sizeof(segInfo)))
			continue;
		const uint16_t ptrFormat = loadLE16(segInfo + 6);
		if (ptrFormat == kChainedPtr64 || ptrFormat == kChainedPtr64Offset) {
			table.chainedPtrFormat = ptrFormat;
			return;
		}
	}
}

bool vmToSliceOffset(const SegmentTable &table, uint64_t vmaddr, uint64_t &outSliceOff) noexcept {
	for (size_t i = 0; i < table.count; ++i) {
		const SegmentRecord &seg = table.entries[i];
		if (seg.filesize == 0)
			continue;
		if (vmaddr >= seg.vmaddr) {
			const uint64_t delta = vmaddr - seg.vmaddr;
			if (delta < seg.filesize && delta < seg.vmsize) {
				outSliceOff = seg.fileoff + delta;
				return true;
			}
		}
	}
	return false;
}

uint64_t decodeObjcPointer(uint64_t raw, const SegmentTable &table, uint64_t maskBits = 0) noexcept {
	if (raw == 0)
		return 0;

	uint64_t dummy = 0;
	if (!table.hasChainedFixups) {
		const uint64_t candidate = raw & ~maskBits;
		return vmToSliceOffset(table, candidate, dummy) ? candidate : 0;
	}

	// Bit 63 marks a dyld bind import rather than a local rebase.
	if ((raw >> 63) != 0)
		return 0;

	// Accept plain unchained pointers if present inside a chained binary.
	const uint64_t plain = raw & ~maskBits;
	if (vmToSliceOffset(table, plain, dummy))
		return plain;

	const uint64_t target = raw & 0xFFFFFFFFFULL;
	if (table.chainedPtrFormat == kChainedPtr64Offset ||
	    (table.chainedPtrFormat == 0 && table.hasTextSegment && target < table.textVmAddr)) {
		if (!table.hasTextSegment || target > UINT64_MAX - table.textVmAddr)
			return 0;
		const uint64_t va = (table.textVmAddr + target) & ~maskBits;
		return vmToSliceOffset(table, va, dummy) ? va : 0;
	}

	const uint64_t va = target & ~maskBits;
	return vmToSliceOffset(table, va, dummy) ? va : 0;
}

bool readCStringAtVm(const ReadCallbacks &reader,
                     uint64_t sliceOffset, uint64_t sliceSize,
                     const SegmentTable &table,
                     uint64_t vmaddr,
                     char *out, size_t outSize) noexcept {
	if (out == nullptr || outSize == 0)
		return false;
	out[0] = '\0';

	uint64_t relOff = 0;
	if (!vmToSliceOffset(table, vmaddr, relOff))
		return false;
	if (relOff >= sliceSize)
		return false;

	size_t toRead = outSize - 1;
	const uint64_t avail = sliceSize - relOff;
	if (static_cast<uint64_t>(toRead) > avail)
		toRead = static_cast<size_t>(avail);
	if (toRead == 0)
		return false;

	if (!readSliceChecked(reader, sliceOffset, sliceSize, relOff, out, toRead))
		return false;
	out[toRead] = '\0';
	return out[0] != '\0';
}

bool parseMachOHeaders(const ReadCallbacks &reader,
                       uint64_t sliceOffset, uint64_t sliceSize,
                       SegmentTable &table) noexcept {
	memset(&table, 0, sizeof(table));

	uint8_t mh[32] {};
	if (!readSliceChecked(reader, sliceOffset, sliceSize, 0, mh, sizeof(mh)))
		return false;
	if (loadLE32(mh) != kMhMagic64 || loadLE32(mh + 4) != kCpuTypeX86_64)
		return false;

	const uint32_t ncmds = loadLE32(mh + 16);
	const uint32_t sizeofcmds = loadLE32(mh + 20);
	if (ncmds == 0 || ncmds > kMaxLoadCommands)
		return false;
	if (!rangeFits(32, sizeofcmds, sliceSize))
		return false;

	uint64_t cmdPos = 32;
	const uint64_t cmdsEnd = 32ULL + sizeofcmds;

	for (uint32_t i = 0; i < ncmds; ++i) {
		if (!rangeFits(cmdPos, 8, cmdsEnd))
			return false;
		uint8_t lcHdr[8] {};
		if (!readSliceChecked(reader, sliceOffset, sliceSize, cmdPos, lcHdr, sizeof(lcHdr)))
			return false;

		const uint32_t cmd = loadLE32(lcHdr);
		const uint32_t cmdsize = loadLE32(lcHdr + 4);
		if (cmdsize < 8 || !rangeFits(cmdPos, cmdsize, cmdsEnd))
			return false;

		if (cmd == kLcSegment64) {
			if (cmdsize < 72)
				return false;
			uint8_t segBuf[72] {};
			if (!readSliceChecked(reader, sliceOffset, sliceSize, cmdPos, segBuf, sizeof(segBuf)))
				return false;

			const uint64_t vmaddr = loadLE64(segBuf + 24);
			const uint64_t vmsize = loadLE64(segBuf + 32);
			const uint64_t fileoff = loadLE64(segBuf + 40);
			const uint64_t filesize = loadLE64(segBuf + 48);
			const uint32_t nsects = loadLE32(segBuf + 64);

			if (!rangeFits(fileoff, filesize, sliceSize))
				return false;
			if (nsects > kMaxSectionsPerSeg)
				return false;
			if (72ULL + static_cast<uint64_t>(nsects) * 80ULL > cmdsize)
				return false;

			if (filesize > 0 && table.count < kMaxSegments) {
				table.entries[table.count++] = SegmentRecord { vmaddr, vmsize, fileoff, filesize };
			}
			if (nameEquals16(segBuf + 8, "__TEXT")) {
				table.textVmAddr = vmaddr;
				table.hasTextSegment = true;
			}

			for (uint32_t s = 0; s < nsects; ++s) {
				uint8_t secBuf[80] {};
				const uint64_t secPos = cmdPos + 72ULL + static_cast<uint64_t>(s) * 80ULL;
				if (!readSliceChecked(reader, sliceOffset, sliceSize, secPos, secBuf, sizeof(secBuf)))
					return false;

				const uint64_t secAddr = loadLE64(secBuf + 32);
				const uint64_t secSize = loadLE64(secBuf + 40);
				const uint32_t secOff = loadLE32(secBuf + 48);

				if (nameEquals16(secBuf + 16, "__TEXT") && nameEquals16(secBuf, "__text")) {
					if (secSize > 0 && secAddr <= UINT64_MAX - secSize) {
						table.textSecStart = secAddr;
						table.textSecEnd = secAddr + secSize;
						table.hasTextSection = true;
					}
				} else if ((nameEquals16(secBuf + 16, "__DATA_CONST") || nameEquals16(secBuf + 16, "__DATA")) &&
				           nameEquals16(secBuf, "__objc_classlist")) {
					if (secSize >= 8 && (secSize % 8) == 0 && rangeFits(secOff, secSize, sliceSize)) {
						table.classListOff = secOff;
						table.classListSize = secSize;
						table.hasClassList = true;
					}
				}
			}
		} else if (cmd == kLcDyldChainedFixups) {
			if (cmdsize >= 16) {
				uint8_t linkeditCmd[16] {};
				if (readSliceChecked(reader, sliceOffset, sliceSize, cmdPos, linkeditCmd, sizeof(linkeditCmd))) {
					table.hasChainedFixups = true;
					inspectChainedFixupsFormat(reader, sliceOffset, sliceSize,
					                           loadLE32(linkeditCmd + 8), loadLE32(linkeditCmd + 12),
					                           table);
				}
			}
		}

		cmdPos += cmdsize;
	}

	return table.hasTextSegment && table.hasTextSection && table.hasClassList;
}

bool populatePatchSite(const ReadCallbacks &reader,
                       uint64_t sliceOffset, uint64_t sliceSize,
                       const SegmentTable &table,
                       uint64_t impVmAddr,
                       const uint8_t (&replacement)[kPatchBytesLen],
                       PatchSite &outSite) noexcept {
	if (impVmAddr < table.textSecStart || impVmAddr >= table.textSecEnd)
		return false;
	if ((table.textSecEnd - impVmAddr) < kPatchBytesLen)
		return false;

	uint64_t impSliceOff = 0;
	if (!vmToSliceOffset(table, impVmAddr, impSliceOff))
		return false;
	if (!rangeFits(impSliceOff, kPatchBytesLen, sliceSize))
		return false;

	uint8_t orig[kPatchBytesLen] {};
	if (!readSliceChecked(reader, sliceOffset, sliceSize, impSliceOff, orig, sizeof(orig)))
		return false;

	outSite.valid = true;
	outSite.fileOffset = sliceOffset + impSliceOff;
	memcpy(outSite.expected, orig, kPatchBytesLen);
	memcpy(outSite.replacement, replacement, kPatchBytesLen);
	outSite.length = static_cast<uint8_t>(kPatchBytesLen);
	return true;
}

bool rangeIntersectsSite(uint64_t rangeStart, uint64_t rangeEnd, const PatchSite &site) noexcept {
	if (!site.valid || site.length == 0)
		return false;
	if (site.fileOffset > UINT64_MAX - site.length)
		return false;
	const uint64_t siteStart = site.fileOffset;
	const uint64_t siteEnd = siteStart + site.length;
	return rangeStart < siteEnd && siteStart < rangeEnd;
}

bool applySingleSite(uint64_t rangeStart, uint64_t rangeEnd,
                     uint8_t *buffer, const PatchSite &site,
                     bool &mismatch) noexcept {
	if (!rangeIntersectsSite(rangeStart, rangeEnd, site))
		return false;

	const uint64_t siteStart = site.fileOffset;
	const uint64_t siteEnd = siteStart + site.length;
	const uint64_t overlapStart = (rangeStart > siteStart) ? rangeStart : siteStart;
	const uint64_t overlapEnd = (rangeEnd < siteEnd) ? rangeEnd : siteEnd;
	const size_t overlapLen = static_cast<size_t>(overlapEnd - overlapStart);
	const size_t bufOff = static_cast<size_t>(overlapStart - rangeStart);
	const size_t siteOff = static_cast<size_t>(overlapStart - siteStart);

	if (memcmp(buffer + bufOff, site.expected + siteOff, overlapLen) != 0) {
		mismatch = true;
		return false;
	}

	memcpy(buffer + bufOff, site.replacement + siteOff, overlapLen);
	return true;
}

} // namespace

bool isSetupAssistantPath(const char *path) noexcept {
	return path != nullptr && strcmp(path, kSetupAssistantPath) == 0;
}

bool isSetupAssistantBasename(const char *name) noexcept {
	return name != nullptr && strcmp(name, kSetupAssistantBasename) == 0;
}

bool shouldPatchNow(int32_t metalAcceleratorCount, bool forcePatch) noexcept {
	return forcePatch || metalAcceleratorCount <= 0;
}

bool rangeOverlapsPlan(uint64_t rangeFileOffset, size_t rangeSize,
                       const ResolvedPlan &plan,
                       bool patchWelcome, bool patchHello) noexcept {
	if (rangeSize == 0 || rangeFileOffset > UINT64_MAX - rangeSize)
		return false;
	const uint64_t rangeEnd = rangeFileOffset + rangeSize;
	if (patchWelcome && rangeIntersectsSite(rangeFileOffset, rangeEnd, plan.skipWelcome))
		return true;
	if (patchHello && rangeIntersectsSite(rangeFileOffset, rangeEnd, plan.showHello))
		return true;
	return false;
}

bool resolveSetupAssistantPlan(const ReadCallbacks &reader,
                               ResolvedPlan &outPlan,
                               bool patchWelcome,
                               bool patchHello) noexcept {
	memset(&outPlan, 0, sizeof(outPlan));
	outPlan.error = "none";

	if (!patchWelcome && !patchHello) {
		outPlan.error = "no-targets-enabled";
		return false;
	}

	uint64_t sliceOffset = 0;
	uint64_t sliceSize = 0;
	if (!locateX86_64Slice(reader, sliceOffset, sliceSize)) {
		outPlan.error = "no-x86_64-slice";
		return false;
	}
	outPlan.sliceOffset = sliceOffset;
	outPlan.sliceSize = sliceSize;

	SegmentTable table {};
	if (!parseMachOHeaders(reader, sliceOffset, sliceSize, table)) {
		outPlan.error = "bad-macho-headers";
		return false;
	}

	const uint64_t rawClassCount = table.classListSize / 8ULL;
	if (rawClassCount == 0 || rawClassCount > kMaxObjcClasses) {
		outPlan.error = "bad-classlist-size";
		return false;
	}
	outPlan.classCount = static_cast<uint32_t>(rawClassCount);

	uint64_t methodListVa = 0;
	for (uint32_t i = 0; i < outPlan.classCount; ++i) {
		uint8_t clsPtrBuf[8] {};
		if (!readSliceChecked(reader, sliceOffset, sliceSize,
		                      table.classListOff + static_cast<uint64_t>(i) * 8ULL,
		                      clsPtrBuf, sizeof(clsPtrBuf))) {
			continue;
		}
		const uint64_t clsVa = decodeObjcPointer(loadLE64(clsPtrBuf), table);
		uint64_t clsOff = 0;
		if (clsVa == 0 || !vmToSliceOffset(table, clsVa, clsOff))
			continue;

		// objc_class: isa(0), superclass(8), cache(16, 16 bytes), bits(32)
		uint8_t clsBitsBuf[8] {};
		if (clsOff > sliceSize - 40ULL ||
		    !readSliceChecked(reader, sliceOffset, sliceSize, clsOff + 32ULL, clsBitsBuf, sizeof(clsBitsBuf)))
			continue;
		const uint64_t roVa = decodeObjcPointer(loadLE64(clsBitsBuf), table, 7ULL);
		uint64_t roOff = 0;
		if (roVa == 0 || !vmToSliceOffset(table, roVa, roOff))
			continue;

		// class_ro_t: flags(0), instanceStart(4), instanceSize(8), reserved(12),
		//             ivarLayout(16), name(24), baseMethods(32)
		uint8_t roFields[16] {};
		if (roOff > sliceSize - 40ULL ||
		    !readSliceChecked(reader, sliceOffset, sliceSize, roOff + 24ULL, roFields, sizeof(roFields)))
			continue;

		const uint64_t nameVa = decodeObjcPointer(loadLE64(roFields), table);
		char className[kMaxSymbolNameLen] {};
		if (nameVa == 0 || !readCStringAtVm(reader, sliceOffset, sliceSize, table,
		                                    nameVa, className, sizeof(className))) {
			continue;
		}

		if (strcmp(className, kTargetClassName) == 0) {
			methodListVa = decodeObjcPointer(loadLE64(roFields + 8), table);
			break;
		}
	}

	if (methodListVa == 0) {
		outPlan.error = "class-not-found";
		return false;
	}

	uint64_t mlOff = 0;
	if (!vmToSliceOffset(table, methodListVa, mlOff)) {
		outPlan.error = "bad-methodlist-va";
		return false;
	}

	uint8_t mlHdr[8] {};
	if (!readSliceChecked(reader, sliceOffset, sliceSize, mlOff, mlHdr, sizeof(mlHdr))) {
		outPlan.error = "bad-methodlist-hdr";
		return false;
	}

	const uint32_t entsizeAndFlags = loadLE32(mlHdr);
	const uint32_t methodCount = loadLE32(mlHdr + 4);
	const bool isRelative = (entsizeAndFlags & kMethodListIsRelative) != 0;
	const bool directSelectors = (entsizeAndFlags & kMethodListDirectSelectors) != 0;
	const uint32_t entsize = entsizeAndFlags & 0xFFFFU;

	if (methodCount == 0 || methodCount > kMaxObjcMethods) {
		outPlan.error = "bad-method-count";
		return false;
	}
	if ((isRelative && entsize < 12U) || (!isRelative && entsize < 24U)) {
		outPlan.error = "bad-method-entsize";
		return false;
	}
	outPlan.methodCount = methodCount;

	for (uint32_t j = 0; j < methodCount; ++j) {
		const uint64_t entryRelFromList = 8ULL + static_cast<uint64_t>(j) * entsize;
		if (mlOff > sliceSize || entryRelFromList > sliceSize - mlOff)
			break;
		if (methodListVa > UINT64_MAX - entryRelFromList)
			break;
		const uint64_t entryOff = mlOff + entryRelFromList;
		const uint64_t entryVa = methodListVa + entryRelFromList;

		uint64_t selVa = 0;
		uint64_t impVa = 0;

		if (!isRelative) {
			uint8_t entry[24] {};
			if (!readSliceChecked(reader, sliceOffset, sliceSize, entryOff, entry, sizeof(entry)))
				break;
			selVa = decodeObjcPointer(loadLE64(entry), table);
			impVa = decodeObjcPointer(loadLE64(entry + 16), table);
		} else {
			uint8_t entry[12] {};
			if (!readSliceChecked(reader, sliceOffset, sliceSize, entryOff, entry, sizeof(entry)))
				break;
			uint64_t nameTargetVa = 0;
			if (!addSignedOffset(entryVa, loadLE32Signed(entry), nameTargetVa))
				continue;
			if (entryVa > UINT64_MAX - 8ULL ||
			    !addSignedOffset(entryVa + 8ULL, loadLE32Signed(entry + 8), impVa)) {
				continue;
			}

			if (directSelectors) {
				selVa = nameTargetVa;
			} else {
				uint64_t selRefOff = 0;
				uint8_t selRefBuf[8] {};
				if (vmToSliceOffset(table, nameTargetVa, selRefOff) &&
				    readSliceChecked(reader, sliceOffset, sliceSize, selRefOff, selRefBuf, sizeof(selRefBuf))) {
					selVa = decodeObjcPointer(loadLE64(selRefBuf), table);
				}
			}
		}

		if (selVa == 0 || impVa == 0)
			continue;

		char selName[kMaxSymbolNameLen] {};
		if (!readCStringAtVm(reader, sliceOffset, sliceSize, table, selVa, selName, sizeof(selName)))
			continue;

		if (patchWelcome && !outPlan.skipWelcome.valid && strcmp(selName, kSkipWelcomeSelector) == 0) {
			populatePatchSite(reader, sliceOffset, sliceSize, table, impVa, kReturnTrueCode, outPlan.skipWelcome);
		} else if (patchHello && !outPlan.showHello.valid && strcmp(selName, kShowHelloSelector) == 0) {
			populatePatchSite(reader, sliceOffset, sliceSize, table, impVa, kReturnFalseCode, outPlan.showHello);
		}

		const bool welcomeDone = !patchWelcome || outPlan.skipWelcome.valid;
		const bool helloDone = !patchHello || outPlan.showHello.valid;
		if (welcomeDone && helloDone)
			break;
	}

	if (patchWelcome && !outPlan.skipWelcome.valid) {
		outPlan.error = "skip-welcome-not-found";
		return false;
	}
	if (patchHello && !outPlan.showHello.valid && !patchWelcome) {
		outPlan.error = "show-hello-not-found";
		return false;
	}

	outPlan.error = "ok";
	return outPlan.skipWelcome.valid || outPlan.showHello.valid;
}

ApplyResult applyPatchesToRange(uint64_t rangeFileOffset,
                                uint8_t *buffer,
                                size_t bufferSize,
                                const ResolvedPlan &plan,
                                bool patchWelcome,
                                bool patchHello) noexcept {
	ApplyResult result { 0, false, false, false };
	if (buffer == nullptr || bufferSize == 0)
		return result;
	if (rangeFileOffset > UINT64_MAX - bufferSize)
		return result;

	const uint64_t rangeStart = rangeFileOffset;
	const uint64_t rangeEnd = rangeStart + bufferSize;

	if (patchWelcome && applySingleSite(rangeStart, rangeEnd, buffer, plan.skipWelcome, result.expectedMismatch)) {
		result.appliedWelcome = true;
		++result.appliedCount;
	}
	if (patchHello && applySingleSite(rangeStart, rangeEnd, buffer, plan.showHello, result.expectedMismatch)) {
		result.appliedHello = true;
		++result.appliedCount;
	}

	return result;
}

} // namespace setupfixup
