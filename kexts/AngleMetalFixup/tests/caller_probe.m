// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include <objc/message.h>
#include <objc/objc.h>
#include <objc/runtime.h>

typedef BOOL (*SupportsFamilyFn)(id, SEL, long);

__attribute__((visibility("default"), noinline))
BOOL probe_supports_family(id device, long family) {
	SEL sel = sel_registerName("supportsFamily:");
	BOOL res = ((SupportsFamilyFn)objc_msgSend)(device, sel, family);
	// Volatile barrier prevents tail-call optimization so return address stays inside this image.
	volatile BOOL keep = res;
	return keep;
}
