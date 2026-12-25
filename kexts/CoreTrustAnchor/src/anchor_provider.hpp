// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#ifndef CORETRUST_ANCHOR_ANCHOR_PROVIDER_HPP
#define CORETRUST_ANCHOR_ANCHOR_PROVIDER_HPP

#include <IOKit/IOService.h>

class CoreTrustAnchorProvider : public IOService {
	OSDeclareDefaultStructors(CoreTrustAnchorProvider)

public:
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;

private:
	bool registerAnchorDict(const OSDictionary *dict, uint32_t &accepted, uint32_t &rejected);
	void publishStatus(uint32_t accepted, uint32_t rejected);
};

namespace ctanchor {
void publishServiceProperties();
} // namespace ctanchor

#endif // CORETRUST_ANCHOR_ANCHOR_PROVIDER_HPP
