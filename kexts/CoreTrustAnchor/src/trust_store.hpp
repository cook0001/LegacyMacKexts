// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef CORETRUST_ANCHOR_TRUST_STORE_HPP
#define CORETRUST_ANCHOR_TRUST_STORE_HPP

#include <stddef.h>
#include <stdint.h>

namespace ctanchor {

constexpr size_t kMaxAnchors = 16;
constexpr size_t kMinSpkiLength = 32;
constexpr size_t kMaxSpkiLength = 768;
constexpr size_t kMinSkidLength = 20;
constexpr size_t kMaxSkidLength = 32;
constexpr size_t kMaxAnchorIdLength = 63;

// Verified from Tahoe 26.7.3 (25G342) CoreTrust.kext _AppleRootFlags;
// overridden dynamically from the loaded CoreTrust image whenever solvable.
constexpr uint64_t kDefaultAppleRootFlags = 0x0002d8e30653fff8ULL;

struct OctetString {
	const uint8_t *data;
	size_t length;
};

static_assert(sizeof(OctetString) == 16, "CoreTrust OctetString ABI size mismatch");

// Matches CoreTrust's internal X.509 certificate structure (0x130 bytes)
// verified against _AppleRootCA, _X509ChainGetAppleRootUsingKeyIdentifier,
// and _X509PolicySetFlagsForRoots.
struct CoreTrustCert {
	uint8_t reserved0[0x58];
	OctetString spki;
	uint8_t reserved1[0x50];
	OctetString skid;
	uint8_t reserved2[0x28];
	uint64_t policyFlags;
	uint8_t reserved3[0x38];
};

static_assert(offsetof(CoreTrustCert, spki) == 0x58, "CoreTrustCert::spki offset mismatch");
static_assert(offsetof(CoreTrustCert, skid) == 0xb8, "CoreTrustCert::skid offset mismatch");
static_assert(offsetof(CoreTrustCert, policyFlags) == 0xf0, "CoreTrustCert::policyFlags offset mismatch");
static_assert(sizeof(CoreTrustCert) == 0x130, "CoreTrustCert size mismatch");

enum class RegisterResult : uint8_t {
	Registered = 0,
	Duplicate = 1,
	InvalidId = 2,
	InvalidSpki = 3,
	InvalidSkid = 4,
	Full = 5,
};

struct AnchorEntry {
	char anchorId[kMaxAnchorIdLength + 1];
	uint8_t spkiBuf[kMaxSpkiLength];
	size_t spkiLen;
	uint8_t skidBuf[kMaxSkidLength];
	size_t skidLen;
	CoreTrustCert cert;
};

bool isValidAnchorId(const char *anchorId) noexcept;
bool isValidDerSpki(const uint8_t *spki, size_t spkiLen) noexcept;
bool isValidSkid(const uint8_t *skid, size_t skidLen) noexcept;

// Policy byte +0x10 bit 0 indicates the policy allows Apple Root CAs
// (verified at _X509PolicySetFlagsForRoots +0x22 and _X509ChainCheckPathWithOptions).
bool policyAllowsAppleRoots(const void *policy) noexcept;

// Detect the Sequoia prologue `testq %rdi, %rdi; je rel32` targeting a `retq`
// inside the function, which Lilu's trampoline copies without relocating rel32.
bool hasNullPolicyEarlyReturnPrologue(const uint8_t *code, size_t maxBytes) noexcept;

class TrustStore {
public:
	void reset() noexcept;

	// Must be called under the external writer lock.
	void setAppleRootFlags(uint64_t flags) noexcept;
	uint64_t appleRootFlags() const noexcept;

	// Must be called under the external writer lock.
	RegisterResult registerAnchor(
		const char *anchorId,
		const uint8_t *spki,
		size_t spkiLen,
		const uint8_t *skid,
		size_t skidLen
	) noexcept;

	// Lock-free readers safe from CoreTrust verification hooks.
	size_t anchorCount() const noexcept;
	const CoreTrustCert *findBySkid(const OctetString *skid) const noexcept;
	bool matchesSpki(const OctetString *spki) const noexcept;
	const char *anchorIdAt(size_t index) const noexcept;

private:
	size_t count_ { 0 };
	uint64_t appleRootFlags_ { kDefaultAppleRootFlags };
	AnchorEntry entries_[kMaxAnchors] {};
};

TrustStore &globalTrustStore() noexcept;

} // namespace ctanchor

#endif // CORETRUST_ANCHOR_TRUST_STORE_HPP
