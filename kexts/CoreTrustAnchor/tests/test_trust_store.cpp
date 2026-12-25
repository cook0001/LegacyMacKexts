// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "trust_store.hpp"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

int gFailures = 0;

void check(bool cond, const char *expr, int line) {
	if (!cond) {
		fprintf(stderr, "FAIL line %d: %s\n", line, expr);
		++gFailures;
	}
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void makeFakeSpki(uint8_t *buf, size_t totalLen, uint8_t tagSeed) {
	// Outer SEQUENCE (0x30 0x82 hi lo) wrapping inner AlgorithmIdentifier SEQUENCE (0x30 ...)
	const size_t contentLen = totalLen - 4;
	buf[0] = 0x30;
	buf[1] = 0x82;
	buf[2] = static_cast<uint8_t>((contentLen >> 8) & 0xFFu);
	buf[3] = static_cast<uint8_t>(contentLen & 0xFFu);
	buf[4] = 0x30;
	buf[5] = 0x0D;
	for (size_t i = 6; i < totalLen; ++i)
		buf[i] = static_cast<uint8_t>((i + tagSeed) & 0xFFu);
}

void makeFakeSkid(uint8_t *buf, size_t len, uint8_t seed) {
	for (size_t i = 0; i < len; ++i)
		buf[i] = static_cast<uint8_t>((seed + i * 7) & 0xFFu);
}

void testValidation() {
	using namespace ctanchor;

	CHECK(isValidAnchorId("dev.patchcraft.root-ca"));
	CHECK(isValidAnchorId("org.example_1.CA"));
	CHECK(!isValidAnchorId(nullptr));
	CHECK(!isValidAnchorId(""));
	CHECK(!isValidAnchorId("bad space"));
	CHECK(!isValidAnchorId("bad/slash"));

	char tooLong[kMaxAnchorIdLength + 2];
	memset(tooLong, 'a', kMaxAnchorIdLength + 1);
	tooLong[kMaxAnchorIdLength + 1] = '\0';
	CHECK(!isValidAnchorId(tooLong));

	uint8_t rsa4096Spki[550];
	makeFakeSpki(rsa4096Spki, sizeof(rsa4096Spki), 1);
	CHECK(isValidDerSpki(rsa4096Spki, sizeof(rsa4096Spki)));

	// Short-form DER length (ECC P-256 = 91 bytes)
	uint8_t eccSpki[91];
	eccSpki[0] = 0x30;
	eccSpki[1] = 89;
	eccSpki[2] = 0x30;
	memset(eccSpki + 3, 0x55, sizeof(eccSpki) - 3);
	CHECK(isValidDerSpki(eccSpki, sizeof(eccSpki)));

	// Reject bad outer tag, mismatched length, indefinite length, non-minimal length, bad inner tag
	rsa4096Spki[0] = 0x31;
	CHECK(!isValidDerSpki(rsa4096Spki, sizeof(rsa4096Spki)));
	makeFakeSpki(rsa4096Spki, sizeof(rsa4096Spki), 1);
	CHECK(!isValidDerSpki(rsa4096Spki, sizeof(rsa4096Spki) - 1));
	rsa4096Spki[1] = 0x80;
	CHECK(!isValidDerSpki(rsa4096Spki, sizeof(rsa4096Spki)));
	makeFakeSpki(rsa4096Spki, sizeof(rsa4096Spki), 1);
	rsa4096Spki[4] = 0x04;
	CHECK(!isValidDerSpki(rsa4096Spki, sizeof(rsa4096Spki)));

	uint8_t nonMinimal[40];
	nonMinimal[0] = 0x30;
	nonMinimal[1] = 0x81;
	nonMinimal[2] = 37; // < 0x80 must use short form
	nonMinimal[3] = 0x30;
	memset(nonMinimal + 4, 0x11, 36);
	CHECK(!isValidDerSpki(nonMinimal, sizeof(nonMinimal)));

	uint8_t skid20[20];
	makeFakeSkid(skid20, sizeof(skid20), 0x10);
	CHECK(isValidSkid(skid20, 20));
	CHECK(isValidSkid(skid20, 32));
	CHECK(!isValidSkid(skid20, 19));
	CHECK(!isValidSkid(skid20, 33));
	CHECK(!isValidSkid(nullptr, 20));
}

void testPolicyAndPrologue() {
	using namespace ctanchor;

	uint8_t policyAllow[0x20] {};
	policyAllow[0x10] = 0x01;
	CHECK(policyAllowsAppleRoots(policyAllow));

	uint8_t policyDeny[0x20] {};
	policyDeny[0x10] = 0x00;
	CHECK(!policyAllowsAppleRoots(policyDeny));
	CHECK(!policyAllowsAppleRoots(nullptr));

	// Sequoia-style prologue: testq %rdi, %rdi; je +0x10 -> lands on ret (0xC3) at offset 9+16=25
	uint8_t sequoiaCode[32] {};
	sequoiaCode[0] = 0x48;
	sequoiaCode[1] = 0x85;
	sequoiaCode[2] = 0xFF;
	sequoiaCode[3] = 0x0F;
	sequoiaCode[4] = 0x84;
	sequoiaCode[5] = 0x10;
	sequoiaCode[25] = 0xC3;
	CHECK(hasNullPolicyEarlyReturnPrologue(sequoiaCode, sizeof(sequoiaCode)));

	// Wrong target opcode (not ret) -> must return false
	sequoiaCode[25] = 0x90;
	CHECK(!hasNullPolicyEarlyReturnPrologue(sequoiaCode, sizeof(sequoiaCode)));

	// Tahoe-style prologue: push %rbp; mov %rsp, %rbp -> must return false
	uint8_t tahoeCode[16] { 0x55, 0x48, 0x89, 0xE5, 0x41, 0x57 };
	CHECK(!hasNullPolicyEarlyReturnPrologue(tahoeCode, sizeof(tahoeCode)));
}

void testStoreLifecycleAndCapacity() {
	using namespace ctanchor;

	TrustStore &store = globalTrustStore();
	store.reset();
	CHECK(store.anchorCount() == 0);
	CHECK(store.appleRootFlags() == kDefaultAppleRootFlags);

	uint8_t spki1[550];
	uint8_t skid1[20];
	makeFakeSpki(spki1, sizeof(spki1), 1);
	makeFakeSkid(skid1, sizeof(skid1), 1);

	CHECK(store.registerAnchor("dev.patchcraft.root-ca", spki1, sizeof(spki1), skid1, sizeof(skid1)) == RegisterResult::Registered);
	CHECK(store.anchorCount() == 1);
	CHECK(strcmp(store.anchorIdAt(0), "dev.patchcraft.root-ca") == 0);
	CHECK(store.anchorIdAt(1) == nullptr);

	// Duplicate ID, SKID, or SPKI all rejected cleanly
	uint8_t spkiOther[550];
	uint8_t skidOther[20];
	makeFakeSpki(spkiOther, sizeof(spkiOther), 99);
	makeFakeSkid(skidOther, sizeof(skidOther), 99);
	CHECK(store.registerAnchor("dev.patchcraft.root-ca", spkiOther, sizeof(spkiOther), skidOther, sizeof(skidOther)) == RegisterResult::Duplicate);
	CHECK(store.registerAnchor("dev.other.ca", spkiOther, sizeof(spkiOther), skid1, sizeof(skid1)) == RegisterResult::Duplicate);
	CHECK(store.registerAnchor("dev.other.ca", spki1, sizeof(spki1), skidOther, sizeof(skidOther)) == RegisterResult::Duplicate);
	CHECK(store.anchorCount() == 1);

	// Lookup by SKID and SPKI
	OctetString qSkid { skid1, sizeof(skid1) };
	const CoreTrustCert *cert = store.findBySkid(&qSkid);
	CHECK(cert != nullptr);
	if (cert != nullptr) {
		CHECK(cert->spki.length == sizeof(spki1));
		CHECK(memcmp(cert->spki.data, spki1, sizeof(spki1)) == 0);
		CHECK(cert->skid.length == sizeof(skid1));
		CHECK(memcmp(cert->skid.data, skid1, sizeof(skid1)) == 0);
		CHECK(cert->policyFlags == kDefaultAppleRootFlags);
	}

	OctetString qSpki { spki1, sizeof(spki1) };
	CHECK(store.matchesSpki(&qSpki));

	OctetString qMissSkid { skidOther, sizeof(skidOther) };
	OctetString qMissSpki { spkiOther, sizeof(spkiOther) };
	CHECK(store.findBySkid(&qMissSkid) == nullptr);
	CHECK(!store.matchesSpki(&qMissSpki));

	// Dynamic _AppleRootFlags update propagates to already-registered entries
	const uint64_t newFlags = 0x000123456789abc0ULL;
	store.setAppleRootFlags(newFlags);
	CHECK(store.appleRootFlags() == newFlags);
	CHECK(cert != nullptr && cert->policyFlags == newFlags);

	// Fill remaining capacity up to kMaxAnchors and verify overflow returns Full
	for (size_t i = 1; i < kMaxAnchors; ++i) {
		char id[32];
		snprintf(id, sizeof(id), "dev.test.anchor-%zu", i);
		uint8_t spki[294];
		uint8_t skid[20];
		makeFakeSpki(spki, sizeof(spki), static_cast<uint8_t>(i + 10));
		makeFakeSkid(skid, sizeof(skid), static_cast<uint8_t>(i + 10));
		CHECK(store.registerAnchor(id, spki, sizeof(spki), skid, sizeof(skid)) == RegisterResult::Registered);
	}
	CHECK(store.anchorCount() == kMaxAnchors);

	uint8_t extraSpki[294];
	uint8_t extraSkid[20];
	makeFakeSpki(extraSpki, sizeof(extraSpki), 200);
	makeFakeSkid(extraSkid, sizeof(extraSkid), 200);
	CHECK(store.registerAnchor("dev.test.overflow", extraSpki, sizeof(extraSpki), extraSkid, sizeof(extraSkid)) == RegisterResult::Full);

	store.reset();
}

} // namespace

int main() {
	testValidation();
	testPolicyAndPrologue();
	testStoreLifecycleAndCapacity();

	if (gFailures != 0) {
		fprintf(stderr, "CoreTrustAnchor host tests failed: %d failure(s)\n", gFailures);
		return 1;
	}
	printf("PASS: CoreTrustAnchor host unit tests passed\n");
	return 0;
}
