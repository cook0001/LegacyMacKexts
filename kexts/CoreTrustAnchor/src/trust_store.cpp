// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "trust_store.hpp"

#include <string.h>

namespace ctanchor {

namespace {

TrustStore gStore;

bool bytesEqual(const uint8_t *a, size_t aLen, const uint8_t *b, size_t bLen) noexcept {
	if (a == nullptr || b == nullptr || aLen != bLen)
		return false;
	return memcmp(a, b, aLen) == 0;
}

bool idsEqual(const char *a, const char *b) noexcept {
	if (a == nullptr || b == nullptr)
		return false;
	return strcmp(a, b) == 0;
}

} // namespace

bool isValidAnchorId(const char *anchorId) noexcept {
	if (anchorId == nullptr || anchorId[0] == '\0')
		return false;

	size_t len = 0;
	for (; anchorId[len] != '\0'; ++len) {
		if (len >= kMaxAnchorIdLength)
			return false;
		const unsigned char ch = static_cast<unsigned char>(anchorId[len]);
		const bool ok = (ch >= 'a' && ch <= 'z') ||
		                (ch >= 'A' && ch <= 'Z') ||
		                (ch >= '0' && ch <= '9') ||
		                ch == '.' || ch == '-' || ch == '_';
		if (!ok)
			return false;
	}
	return len > 0;
}

bool isValidDerSpki(const uint8_t *spki, size_t spkiLen) noexcept {
	if (spki == nullptr || spkiLen < kMinSpkiLength || spkiLen > kMaxSpkiLength)
		return false;

	// DER SubjectPublicKeyInfo must start with an ASN.1 SEQUENCE tag (0x30).
	if (spki[0] != 0x30)
		return false;

	const uint8_t lenByte = spki[1];
	size_t headerLen = 2;
	size_t contentLen = 0;

	if ((lenByte & 0x80u) == 0) {
		contentLen = lenByte;
	} else {
		const size_t numOctets = static_cast<size_t>(lenByte & 0x7fu);
		if (numOctets == 0 || numOctets > 2 || 2 + numOctets > spkiLen)
			return false;
		// Enforce minimal DER length encoding (no leading zero byte).
		if (spki[2] == 0x00)
			return false;
		for (size_t i = 0; i < numOctets; ++i)
			contentLen = (contentLen << 8) | spki[2 + i];
		if (contentLen < 0x80u)
			return false;
		headerLen = 2 + numOctets;
	}

	if (headerLen + contentLen != spkiLen)
		return false;

	// First inner element of SubjectPublicKeyInfo is AlgorithmIdentifier (SEQUENCE 0x30).
	return headerLen < spkiLen && spki[headerLen] == 0x30;
}

bool isValidSkid(const uint8_t *skid, size_t skidLen) noexcept {
	return skid != nullptr && skidLen >= kMinSkidLength && skidLen <= kMaxSkidLength;
}

bool policyAllowsAppleRoots(const void *policy) noexcept {
	if (policy == nullptr)
		return false;
	const auto *bytes = static_cast<const uint8_t *>(policy);
	return (bytes[0x10] & 0x01u) != 0;
}

bool hasNullPolicyEarlyReturnPrologue(const uint8_t *code, size_t maxBytes) noexcept {
	// `testq %rdi, %rdi` (48 85 FF) followed by `je rel32` (0F 84 xx xx xx xx).
	if (code == nullptr || maxBytes < 10)
		return false;
	if (code[0] != 0x48 || code[1] != 0x85 || code[2] != 0xFF || code[3] != 0x0F || code[4] != 0x84)
		return false;

	const uint32_t rawDisp = static_cast<uint32_t>(code[5]) |
	                         (static_cast<uint32_t>(code[6]) << 8) |
	                         (static_cast<uint32_t>(code[7]) << 16) |
	                         (static_cast<uint32_t>(code[8]) << 24);
	const int32_t disp = static_cast<int32_t>(rawDisp);
	if (disp <= 0)
		return false;

	const size_t targetOffset = 9u + static_cast<size_t>(disp);
	if (targetOffset >= maxBytes)
		return false;

	return code[targetOffset] == 0xC3;
}

void TrustStore::reset() noexcept {
	__atomic_store_n(&count_, static_cast<size_t>(0), __ATOMIC_RELEASE);
	__atomic_store_n(&appleRootFlags_, kDefaultAppleRootFlags, __ATOMIC_RELEASE);
	memset(entries_, 0, sizeof(entries_));
}

void TrustStore::setAppleRootFlags(uint64_t flags) noexcept {
	if (flags == 0)
		return;
	__atomic_store_n(&appleRootFlags_, flags, __ATOMIC_RELEASE);
	const size_t n = __atomic_load_n(&count_, __ATOMIC_ACQUIRE);
	for (size_t i = 0; i < n && i < kMaxAnchors; ++i) {
		__atomic_store_n(&entries_[i].cert.policyFlags, flags, __ATOMIC_RELEASE);
	}
}

uint64_t TrustStore::appleRootFlags() const noexcept {
	return __atomic_load_n(&appleRootFlags_, __ATOMIC_ACQUIRE);
}

RegisterResult TrustStore::registerAnchor(
	const char *anchorId,
	const uint8_t *spki,
	size_t spkiLen,
	const uint8_t *skid,
	size_t skidLen
) noexcept {
	if (!isValidAnchorId(anchorId))
		return RegisterResult::InvalidId;
	if (!isValidDerSpki(spki, spkiLen))
		return RegisterResult::InvalidSpki;
	if (!isValidSkid(skid, skidLen))
		return RegisterResult::InvalidSkid;

	const size_t current = __atomic_load_n(&count_, __ATOMIC_ACQUIRE);
	for (size_t i = 0; i < current && i < kMaxAnchors; ++i) {
		const AnchorEntry &existing = entries_[i];
		if (idsEqual(existing.anchorId, anchorId) ||
		    bytesEqual(existing.skidBuf, existing.skidLen, skid, skidLen) ||
		    bytesEqual(existing.spkiBuf, existing.spkiLen, spki, spkiLen)) {
			return RegisterResult::Duplicate;
		}
	}

	if (current >= kMaxAnchors)
		return RegisterResult::Full;

	AnchorEntry &slot = entries_[current];
	memset(&slot, 0, sizeof(slot));

	const size_t idLen = strlen(anchorId);
	memcpy(slot.anchorId, anchorId, idLen);
	slot.anchorId[idLen] = '\0';

	memcpy(slot.spkiBuf, spki, spkiLen);
	slot.spkiLen = spkiLen;

	memcpy(slot.skidBuf, skid, skidLen);
	slot.skidLen = skidLen;

	slot.cert.spki.data = slot.spkiBuf;
	slot.cert.spki.length = slot.spkiLen;
	slot.cert.skid.data = slot.skidBuf;
	slot.cert.skid.length = slot.skidLen;
	slot.cert.policyFlags = __atomic_load_n(&appleRootFlags_, __ATOMIC_ACQUIRE);

	__atomic_store_n(&count_, current + 1, __ATOMIC_RELEASE);
	return RegisterResult::Registered;
}

size_t TrustStore::anchorCount() const noexcept {
	return __atomic_load_n(&count_, __ATOMIC_ACQUIRE);
}

const CoreTrustCert *TrustStore::findBySkid(const OctetString *skid) const noexcept {
	if (skid == nullptr || skid->data == nullptr || skid->length < kMinSkidLength || skid->length > kMaxSkidLength)
		return nullptr;

	const size_t n = __atomic_load_n(&count_, __ATOMIC_ACQUIRE);
	for (size_t i = 0; i < n && i < kMaxAnchors; ++i) {
		const AnchorEntry &entry = entries_[i];
		if (bytesEqual(entry.skidBuf, entry.skidLen, skid->data, skid->length))
			return &entry.cert;
	}
	return nullptr;
}

bool TrustStore::matchesSpki(const OctetString *spki) const noexcept {
	if (spki == nullptr || spki->data == nullptr || spki->length < kMinSpkiLength || spki->length > kMaxSpkiLength)
		return false;

	const size_t n = __atomic_load_n(&count_, __ATOMIC_ACQUIRE);
	for (size_t i = 0; i < n && i < kMaxAnchors; ++i) {
		const AnchorEntry &entry = entries_[i];
		if (bytesEqual(entry.spkiBuf, entry.spkiLen, spki->data, spki->length))
			return true;
	}
	return false;
}

const char *TrustStore::anchorIdAt(size_t index) const noexcept {
	const size_t n = __atomic_load_n(&count_, __ATOMIC_ACQUIRE);
	if (index >= n || index >= kMaxAnchors)
		return nullptr;
	return entries_[index].anchorId;
}

TrustStore &globalTrustStore() noexcept {
	return gStore;
}

} // namespace ctanchor
