// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "anchor_provider.hpp"
#include "coretrust_hooks.hpp"
#include "trust_store.hpp"

#include <Headers/kern_util.hpp>
#include <Headers/plugin_start.hpp>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>

OSDefineMetaClassAndStructors(CoreTrustAnchorProvider, IOService)

namespace ctanchor {

void publishServiceProperties() {
	if (ADDPR(selfInstance) == nullptr)
		return;

	const HookStats stats = getHookStats();
	ADDPR(selfInstance)->setProperty("CoreTrustHooked", stats.hooked);
	ADDPR(selfInstance)->setProperty("SkipNativeNullPolicy", stats.skipNativeNullPolicy);
	ADDPR(selfInstance)->setProperty("AppleRootFlags", stats.appleRootFlags, 64);

	TrustStore &store = globalTrustStore();
	const size_t count = store.anchorCount();
	ADDPR(selfInstance)->setProperty("AnchorCount", static_cast<uint64_t>(count), 64);

	OSArray *loaded = OSArray::withCapacity(static_cast<unsigned int>(count));
	if (loaded != nullptr) {
		for (size_t i = 0; i < count; ++i) {
			const char *id = store.anchorIdAt(i);
			if (id == nullptr)
				continue;
			OSString *s = OSString::withCString(id);
			if (s != nullptr) {
				loaded->setObject(s);
				s->release();
			}
		}
		ADDPR(selfInstance)->setProperty("LoadedAnchors", loaded);
		loaded->release();
	}
}

} // namespace ctanchor

namespace {

constexpr const char *kPropAnchorsArray = "CoreTrustAnchors";
constexpr const char *kPropAnchorId = "CoreTrustAnchorID";
constexpr const char *kPropRootSpki = "CoreTrustRootSPKI";
constexpr const char *kPropRootSkid = "CoreTrustRootSKID";

} // namespace

bool CoreTrustAnchorProvider::registerAnchorDict(const OSDictionary *dict, uint32_t &accepted, uint32_t &rejected) {
	if (dict == nullptr) {
		++rejected;
		return false;
	}

	const auto *idStr = OSDynamicCast(OSString, dict->getObject(kPropAnchorId));
	const auto *spkiData = OSDynamicCast(OSData, dict->getObject(kPropRootSpki));
	const auto *skidData = OSDynamicCast(OSData, dict->getObject(kPropRootSkid));

	if (idStr == nullptr || spkiData == nullptr || skidData == nullptr) {
		SYSLOG("ctanchor", "codeless anchor entry missing required keys (%s, %s, %s)",
		       kPropAnchorId, kPropRootSpki, kPropRootSkid);
		++rejected;
		return false;
	}

	const char *anchorId = idStr->getCStringNoCopy();
	const auto *spkiBytes = static_cast<const uint8_t *>(spkiData->getBytesNoCopy());
	const size_t spkiLen = static_cast<size_t>(spkiData->getLength());
	const auto *skidBytes = static_cast<const uint8_t *>(skidData->getBytesNoCopy());
	const size_t skidLen = static_cast<size_t>(skidData->getLength());

	ctanchor::lockStore();
	const ctanchor::RegisterResult res = ctanchor::globalTrustStore().registerAnchor(
		anchorId, spkiBytes, spkiLen, skidBytes, skidLen
	);
	ctanchor::unlockStore();

	if (res == ctanchor::RegisterResult::Registered) {
		SYSLOG("ctanchor", "registered anchor '%s' (spki=%zuB skid=%zuB)", anchorId, spkiLen, skidLen);
		++accepted;
		return true;
	}
	if (res == ctanchor::RegisterResult::Duplicate) {
		SYSLOG("ctanchor", "anchor '%s' already registered, skipping duplicate", anchorId);
		return true;
	}

	SYSLOG("ctanchor", "rejected anchor '%s' (code=%u spki=%zuB skid=%zuB)",
	       anchorId != nullptr ? anchorId : "<null>",
	       static_cast<unsigned>(res), spkiLen, skidLen);
	++rejected;
	return false;
}

void CoreTrustAnchorProvider::publishStatus(uint32_t accepted, uint32_t rejected) {
	const ctanchor::HookStats stats = ctanchor::getHookStats();
	setProperty("CoreTrustHooked", stats.hooked);
	setProperty("AppleRootFlags", stats.appleRootFlags, 64);
	setProperty("AcceptedAnchors", static_cast<uint64_t>(accepted), 32);
	setProperty("RejectedAnchors", static_cast<uint64_t>(rejected), 32);
	setProperty("TotalAnchors", static_cast<uint64_t>(ctanchor::globalTrustStore().anchorCount()), 32);
	ctanchor::publishServiceProperties();
}

bool CoreTrustAnchorProvider::start(IOService *provider) {
	if (!ADDPR(startSuccess))
		return false;

	if (!IOService::start(provider))
		return false;

	uint32_t accepted = 0;
	uint32_t rejected = 0;

	OSObject *anchorsProp = copyProperty(kPropAnchorsArray);
	if (anchorsProp != nullptr) {
		const auto *anchorsArr = OSDynamicCast(OSArray, anchorsProp);
		if (anchorsArr != nullptr) {
			const unsigned int count = anchorsArr->getCount();
			for (unsigned int i = 0; i < count; ++i) {
				const auto *entryDict = OSDynamicCast(OSDictionary, anchorsArr->getObject(i));
				registerAnchorDict(entryDict, accepted, rejected);
			}
		} else {
			SYSLOG("ctanchor", "%s property must be an array of dictionaries", kPropAnchorsArray);
			++rejected;
		}
		anchorsProp->release();
	} else {
		OSObject *idProp = copyProperty(kPropAnchorId);
		OSObject *spkiProp = copyProperty(kPropRootSpki);
		OSObject *skidProp = copyProperty(kPropRootSkid);
		if (idProp != nullptr && spkiProp != nullptr && skidProp != nullptr) {
			OSDictionary *single = OSDictionary::withCapacity(3);
			if (single != nullptr) {
				single->setObject(kPropAnchorId, idProp);
				single->setObject(kPropRootSpki, spkiProp);
				single->setObject(kPropRootSkid, skidProp);
				registerAnchorDict(single, accepted, rejected);
				single->release();
			}
		} else {
			SYSLOG("ctanchor", "provider started with no anchor properties");
			++rejected;
		}
		OSSafeReleaseNULL(idProp);
		OSSafeReleaseNULL(spkiProp);
		OSSafeReleaseNULL(skidProp);
	}

	publishStatus(accepted, rejected);
	registerService();
	return true;
}

void CoreTrustAnchorProvider::stop(IOService *provider) {
	IOService::stop(provider);
}
