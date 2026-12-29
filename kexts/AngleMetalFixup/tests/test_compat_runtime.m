// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#import <Foundation/Foundation.h>
#include <assert.h>
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "angle_metal_compat.h"
#include "angle_policy.h"

enum {
	kFamilyApple1 = 1001L,
	kFamilyMac1 = 2001L,
	kFamilyMac2 = 2002L,
};

typedef BOOL (*ProbeFn)(id, long);

@interface MockBaseMTLDevice : NSObject {
	BOOL _nativeMac1;
	BOOL _nativeMac2;
}
- (instancetype)initWithMac1:(BOOL)mac1 mac2:(BOOL)mac2;
- (BOOL)supportsFamily:(long)family;
@end

@implementation MockBaseMTLDevice
- (instancetype)initWithMac1:(BOOL)mac1 mac2:(BOOL)mac2 {
	self = [super init];
	if (self) {
		_nativeMac1 = mac1;
		_nativeMac2 = mac2;
	}
	return self;
}

- (BOOL)supportsFamily:(long)family {
	if (family == kFamilyMac1)
		return _nativeMac1;
	if (family == kFamilyMac2)
		return _nativeMac2;
	return NO;
}
@end

@interface MockLegacyCompileOptions : NSObject {
	BOOL _fastMath;
}
- (BOOL)fastMathEnabled;
- (void)setFastMathEnabled:(BOOL)enabled;
@end

@implementation MockLegacyCompileOptions
- (BOOL)fastMathEnabled {
	return _fastMath;
}
- (void)setFastMathEnabled:(BOOL)enabled {
	_fastMath = enabled;
}
@end

@interface MockNativeCompileOptions : NSObject {
	BOOL _fastMath;
	long _mathMode;
	long _fpFuncs;
}
- (BOOL)fastMathEnabled;
- (void)setFastMathEnabled:(BOOL)enabled;
- (long)mathMode;
- (void)setMathMode:(long)mode;
- (long)mathFloatingPointFunctions;
- (void)setMathFloatingPointFunctions:(long)funcs;
@end

@implementation MockNativeCompileOptions
- (BOOL)fastMathEnabled { return _fastMath; }
- (void)setFastMathEnabled:(BOOL)enabled { _fastMath = enabled; }
- (long)mathMode { return _mathMode; }
- (void)setMathMode:(long)mode { _mathMode = mode; }
- (long)mathFloatingPointFunctions { return _fpFuncs; }
- (void)setMathFloatingPointFunctions:(long)funcs { _fpFuncs = funcs; }
@end

static id make_mock_device(const char *subclass_name, BOOL mac1, BOOL mac2) {
	Class sub = objc_getClass(subclass_name);
	if (sub == Nil) {
		sub = objc_allocateClassPair([MockBaseMTLDevice class], subclass_name, 0);
		assert(sub != Nil);
		objc_registerClassPair(sub);
	}
	return [[(id)sub alloc] initWithMac1:mac1 mac2:mac2];
}

static ProbeFn load_probe(const char *callers_dir, const char *image_name, void **out_handle) {
	char path[1024];
	int n = snprintf(path, sizeof(path), "%s/%s", callers_dir, image_name);
	assert(n > 0 && (size_t)n < sizeof(path));
	void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	if (handle == NULL) {
		fprintf(stderr, "dlopen(%s) failed: %s\n", path, dlerror());
		abort();
	}
	void *sym = dlsym(handle, "probe_supports_family");
	assert(sym != NULL);
	*out_handle = handle;
	return (ProbeFn)sym;
}

__attribute__((noinline))
static BOOL direct_self_query(id device, long family) {
	BOOL res = [device supportsFamily:family];
	volatile BOOL keep = res;
	return keep;
}

typedef struct ThreadProbeArgs {
	id dev_intel;
	id dev_kepler;
	ProbeFn p_angle;
	ProbeFn p_chrome;
	ProbeFn p_xul;
	ProbeFn p_webgpu;
	int iterations;
} ThreadProbeArgs;

static void *thread_probe_worker(void *arg) {
	const ThreadProbeArgs *a = (const ThreadProbeArgs *)arg;
	for (int i = 0; i < a->iterations; ++i) {
		assert(a->p_angle(a->dev_intel, kFamilyMac2) == YES);
		assert(a->p_chrome(a->dev_kepler, kFamilyMac2) == YES);
		assert(a->p_xul(a->dev_intel, kFamilyMac2) == NO);
		assert(a->p_webgpu(a->dev_kepler, kFamilyMac2) == NO);
	}
	return NULL;
}

int main(int argc, char **argv) {
	assert(argc == 2);
	const char *callers_dir = argv[1];

	// 1. Version and constructor gating for non-browser process ("test_compat_runtime").
	assert(strcmp(angle_metal_compat_version(), "0.1.3") == 0);
	assert(!angle_metal_compat_is_installed());
	assert(getenv("ANGLE_FEATURE_OVERRIDES_DISABLED") == NULL);
	assert(getenv("ANGLE_FEATURE_OVERRIDES_ENABLED") == NULL);

	// 2. Non-browser process names must be ignored cleanly.
	assert(!angle_metal_compat_install_for_classes(
		"WindowServer", "MockBaseMTLDevice", "MockLegacyCompileOptions"
	));
	assert(!angle_metal_compat_install_for_classes(
		"Safari", "MockBaseMTLDevice", "MockLegacyCompileOptions"
	));
	assert(!angle_metal_compat_install_for_classes(
		"Google Chrome", "MockBaseMTLDevice", "MockLegacyCompileOptions"
	));
	assert(getenv("ANGLE_FEATURE_OVERRIDES_DISABLED") == NULL);

	// 3. Kill switch must prevent installation even for a matched browser helper.
	assert(setenv(ANGLE_METAL_COMPAT_DISABLE_ENV, "1", 1) == 0);
	assert(!angle_metal_compat_install_for_classes(
		"Google Chrome Helper (GPU)", "MockBaseMTLDevice", "MockLegacyCompileOptions"
	));
	assert(unsetenv(ANGLE_METAL_COMPAT_DISABLE_ENV) == 0);

	// 4. Respect user-provided ANGLE_FEATURE_OVERRIDES_DISABLED (overwrite = 0)
	// and never touch ANGLE_FEATURE_OVERRIDES_ENABLED.
	assert(setenv("ANGLE_FEATURE_OVERRIDES_DISABLED", "customDisabledFeature", 1) == 0);
	assert(setenv("ANGLE_FEATURE_OVERRIDES_ENABLED", "customUserFeature", 1) == 0);
	assert(angle_metal_compat_install_for_classes(
		"Google Chrome Helper (GPU)", "MockBaseMTLDevice", "MockLegacyCompileOptions"
	));
	assert(strcmp(getenv("ANGLE_FEATURE_OVERRIDES_DISABLED"), "customDisabledFeature") == 0);
	assert(strcmp(getenv("ANGLE_FEATURE_OVERRIDES_ENABLED"), "customUserFeature") == 0);

	// 5. Idempotent re-install populates unset disabled defaults, leaves enabled unset, and preserves swizzle.
	assert(unsetenv("ANGLE_FEATURE_OVERRIDES_DISABLED") == 0);
	assert(unsetenv("ANGLE_FEATURE_OVERRIDES_ENABLED") == 0);
	assert(angle_metal_compat_install_for_classes(
		"com.apple.WebKit.GPU", "MockBaseMTLDevice", "MockNativeCompileOptions"
	));
	assert(strcmp(getenv("ANGLE_FEATURE_OVERRIDES_DISABLED"), kAngleDisabledFeaturesDefault) == 0);
	assert(getenv("ANGLE_FEATURE_OVERRIDES_ENABLED") == NULL);

	// 6. Dual-GPU & caller-image discrimination matrix via real dlopen/dladdr.
	void *h_chrome = NULL, *h_angle = NULL, *h_webcore = NULL, *h_xul = NULL, *h_webgpu = NULL;
	ProbeFn p_chrome = load_probe(callers_dir, "Google Chrome Framework", &h_chrome);
	ProbeFn p_angle = load_probe(callers_dir, "libANGLE-shared.dylib", &h_angle);
	ProbeFn p_webcore = load_probe(callers_dir, "WebCore", &h_webcore);
	ProbeFn p_xul = load_probe(callers_dir, "XUL", &h_xul);
	ProbeFn p_webgpu = load_probe(callers_dir, "WebGPU", &h_webgpu);

	id dev_intel = make_mock_device("MTLIGAccelDevice", YES, NO);
	id dev_kepler = make_mock_device("NVMTLDevice", YES, NO);
	id dev_amd = make_mock_device("AMDMTLBronzeDevice", YES, YES);
	id dev_other = make_mock_device("VirtualStubDevice", YES, NO);
	id dev_broken = make_mock_device("MTLIGBrokenDevice", NO, NO);

	// Intel Mac1: Mac2 allowed ONLY for ANGLE/WebCore/Chromium callers.
	assert(p_chrome(dev_intel, kFamilyMac2) == YES);
	assert(p_angle(dev_intel, kFamilyMac2) == YES);
	assert(p_webcore(dev_intel, kFamilyMac2) == YES);
	assert(p_xul(dev_intel, kFamilyMac2) == NO);
	assert(p_webgpu(dev_intel, kFamilyMac2) == NO);
	assert(direct_self_query(dev_intel, kFamilyMac2) == NO);
	assert(p_chrome(dev_intel, kFamilyMac1) == YES);
	assert(p_chrome(dev_intel, kFamilyApple1) == NO);

	// NVIDIA Kepler Mac1: same caller scoping works simultaneously in the same process.
	assert(p_chrome(dev_kepler, kFamilyMac2) == YES);
	assert(p_angle(dev_kepler, kFamilyMac2) == YES);
	assert(p_webcore(dev_kepler, kFamilyMac2) == YES);
	assert(p_xul(dev_kepler, kFamilyMac2) == NO);
	assert(p_webgpu(dev_kepler, kFamilyMac2) == NO);
	assert(direct_self_query(dev_kepler, kFamilyMac2) == NO);
	assert(p_chrome(dev_kepler, kFamilyMac1) == YES);
	assert(p_chrome(dev_kepler, kFamilyApple1) == NO);

	// Native Mac2 GPU (AMD dGPU on dual-GPU Mac): unaffected for every caller.
	assert(p_chrome(dev_amd, kFamilyMac2) == YES);
	assert(p_xul(dev_amd, kFamilyMac2) == YES);
	assert(p_webgpu(dev_amd, kFamilyMac2) == YES);
	assert(direct_self_query(dev_amd, kFamilyMac2) == YES);

	// Unclassified device & non-Mac1 device: never promoted.
	assert(p_chrome(dev_other, kFamilyMac2) == NO);
	assert(p_angle(dev_other, kFamilyMac2) == NO);
	assert(p_chrome(dev_broken, kFamilyMac2) == NO);
	assert(p_angle(dev_broken, kFamilyMac2) == NO);

	// 7. Conditional MTLCompileOptionsInternal math property fallbacks.
	MockLegacyCompileOptions *legacy = [[MockLegacyCompileOptions alloc] init];
	SEL sel_set_mm = sel_registerName("setMathMode:");
	SEL sel_get_mm = sel_registerName("mathMode");
	SEL sel_set_fp = sel_registerName("setMathFloatingPointFunctions:");
	SEL sel_get_fp = sel_registerName("mathFloatingPointFunctions");

	assert([legacy respondsToSelector:sel_set_mm]);
	assert([legacy respondsToSelector:sel_get_mm]);
	assert([legacy respondsToSelector:sel_set_fp]);
	assert([legacy respondsToSelector:sel_get_fp]);

	((void (*)(id, SEL, long))objc_msgSend)(legacy, sel_set_mm, 2L);
	assert([legacy fastMathEnabled] == YES);
	assert(((long (*)(id, SEL))objc_msgSend)(legacy, sel_get_mm) == 2L);

	((void (*)(id, SEL, long))objc_msgSend)(legacy, sel_set_mm, 0L);
	assert([legacy fastMathEnabled] == NO);
	assert(((long (*)(id, SEL))objc_msgSend)(legacy, sel_get_mm) == 0L);

	((void (*)(id, SEL, long))objc_msgSend)(legacy, sel_set_mm, 1L);
	assert([legacy fastMathEnabled] == NO);
	assert(((long (*)(id, SEL))objc_msgSend)(legacy, sel_get_mm) == 0L);

	((void (*)(id, SEL, long))objc_msgSend)(legacy, sel_set_fp, 1L);
	assert(((long (*)(id, SEL))objc_msgSend)(legacy, sel_get_fp) == 0L);

	// Native macOS 15+ compile options class must keep its original methods intact.
	MockNativeCompileOptions *native_opts = [[MockNativeCompileOptions alloc] init];
	[native_opts setMathMode:1L];
	[native_opts setMathFloatingPointFunctions:1L];
	assert([native_opts mathMode] == 1L);
	assert([native_opts mathFloatingPointFunctions] == 1L);

	// 8. Hot-path cache stability under multi-threaded concurrency and dyld image unloads.
	ThreadProbeArgs worker_args = {
		.dev_intel = dev_intel,
		.dev_kepler = dev_kepler,
		.p_angle = p_angle,
		.p_chrome = p_chrome,
		.p_xul = p_xul,
		.p_webgpu = p_webgpu,
		.iterations = 25000,
	};
	pthread_t threads[4];
	for (size_t t = 0; t < 4; ++t)
		assert(pthread_create(&threads[t], NULL, thread_probe_worker, &worker_args) == 0);
	for (size_t t = 0; t < 4; ++t)
		assert(pthread_join(threads[t], NULL) == 0);

	// Unload and reload caller images to verify _dyld_register_func_for_remove_image
	// invalidates cached PCs cleanly across dlclose/dlopen cycles.
	dlclose(h_angle);
	dlclose(h_xul);
	h_angle = NULL;
	h_xul = NULL;
	p_angle = load_probe(callers_dir, "libANGLE-shared.dylib", &h_angle);
	p_xul = load_probe(callers_dir, "XUL", &h_xul);
	assert(p_angle(dev_intel, kFamilyMac2) == YES);
	assert(p_angle(dev_kepler, kFamilyMac2) == YES);
	assert(p_xul(dev_intel, kFamilyMac2) == NO);
	assert(p_xul(dev_kepler, kFamilyMac2) == NO);

	[dev_intel release];
	[dev_kepler release];
	[dev_amd release];
	[dev_other release];
	[dev_broken release];
	[legacy release];
	[native_opts release];

	dlclose(h_chrome);
	dlclose(h_angle);
	dlclose(h_webcore);
	dlclose(h_xul);
	dlclose(h_webgpu);

	puts("test_compat_runtime passed.");
	return 0;
}
