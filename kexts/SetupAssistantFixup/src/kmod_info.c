// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include <mach/kmod.h>

#define LMK_STR_INNER(x) #x
#define LMK_STR(x) LMK_STR_INNER(x)

extern kern_return_t _start(kmod_info_t *ki, void *data);
extern kern_return_t _stop(kmod_info_t *ki, void *data);
extern kern_return_t SetupAssistantFixup_kern_start(kmod_info_t *ki, void *data);
extern kern_return_t SetupAssistantFixup_kern_stop(kmod_info_t *ki, void *data);

__private_extern__ kmod_start_func_t *_realmain = SetupAssistantFixup_kern_start;
__private_extern__ kmod_stop_func_t *_antimain = SetupAssistantFixup_kern_stop;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;

KMOD_EXPLICIT_DECL(org.legacymackexts.SetupAssistantFixup, LMK_STR(MODULE_VERSION), _start, _stop)
