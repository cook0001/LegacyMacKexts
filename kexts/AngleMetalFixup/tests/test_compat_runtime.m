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

typedef struct TestMTLSize {
	uint64_t width;
	uint64_t height;
	uint64_t depth;
} TestMTLSize;

typedef BOOL (*ProbeFn)(id, long);

@interface MockBaseMTLDevice : NSObject {
	BOOL _nativeMac1;
	BOOL _nativeMac2;
	NSString *_lastSyncSource;
	NSString *_lastAsyncSource;
	id _lastSyncOptions;
	id _lastAsyncOptions;
}
- (instancetype)initWithMac1:(BOOL)mac1 mac2:(BOOL)mac2;
- (BOOL)supportsFamily:(long)family;
- (id)newLibraryWithSource:(NSString *)source options:(id)options error:(NSError **)error;
- (void)newLibraryWithSource:(NSString *)source options:(id)options completionHandler:(void (^)(id, NSError *))handler;
- (NSString *)lastSyncSource;
- (NSString *)lastAsyncSource;
- (id)lastSyncOptions;
- (id)lastAsyncOptions;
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

- (void)dealloc {
	[_lastSyncSource release];
	[_lastAsyncSource release];
	[_lastSyncOptions release];
	[_lastAsyncOptions release];
	[super dealloc];
}

- (BOOL)supportsFamily:(long)family {
	if (family == kFamilyMac1)
		return _nativeMac1;
	if (family == kFamilyMac2)
		return _nativeMac2;
	return NO;
}

- (id)newLibraryWithSource:(NSString *)source options:(id)options error:(NSError **)error {
	if (error != NULL)
		*error = nil;
	[_lastSyncSource release];
	_lastSyncSource = [source retain];
	[_lastSyncOptions release];
	_lastSyncOptions = [options retain];
	return [source retain];
}

- (void)newLibraryWithSource:(NSString *)source options:(id)options completionHandler:(void (^)(id, NSError *))handler {
	[_lastAsyncSource release];
	_lastAsyncSource = [source retain];
	[_lastAsyncOptions release];
	_lastAsyncOptions = [options retain];
	if (handler != nil)
		handler(source, nil);
}

- (NSString *)lastSyncSource {
	return _lastSyncSource;
}

- (NSString *)lastAsyncSource {
	return _lastAsyncSource;
}

- (id)lastSyncOptions {
	return _lastSyncOptions;
}

- (id)lastAsyncOptions {
	return _lastAsyncOptions;
}
@end

@interface MockLegacyCompileOptions : NSObject {
	BOOL _fastMath;
	unsigned long _languageVersion;
}
- (BOOL)fastMathEnabled;
- (void)setFastMathEnabled:(BOOL)enabled;
- (unsigned long)languageVersion;
- (void)setLanguageVersion:(unsigned long)ver;
@end

@implementation MockLegacyCompileOptions
- (BOOL)fastMathEnabled {
	return _fastMath;
}
- (void)setFastMathEnabled:(BOOL)enabled {
	_fastMath = enabled;
}
- (unsigned long)languageVersion {
	return _languageVersion;
}
- (void)setLanguageVersion:(unsigned long)ver {
	_languageVersion = ver;
}
@end

@interface MockNativeCompileOptions : NSObject <NSCopying> {
	BOOL _fastMath;
	long _mathMode;
	long _fpFuncs;
	BOOL _enableLogging;
	unsigned long _languageVersion;
	unsigned long _maxTotalThreads;
	TestMTLSize _requiredThreads;
}
- (BOOL)fastMathEnabled;
- (void)setFastMathEnabled:(BOOL)enabled;
- (long)mathMode;
- (void)setMathMode:(long)mode;
- (long)mathFloatingPointFunctions;
- (void)setMathFloatingPointFunctions:(long)funcs;
- (BOOL)enableLogging;
- (void)setEnableLogging:(BOOL)enabled;
- (unsigned long)languageVersion;
- (void)setLanguageVersion:(unsigned long)ver;
- (unsigned long)maxTotalThreadsPerThreadgroup;
- (void)setMaxTotalThreadsPerThreadgroup:(unsigned long)n;
- (TestMTLSize)requiredThreadsPerThreadgroup;
- (void)setRequiredThreadsPerThreadgroup:(TestMTLSize)sz;
@end

@implementation MockNativeCompileOptions
- (id)copyWithZone:(NSZone *)zone {
	MockNativeCompileOptions *c = [[[self class] allocWithZone:zone] init];
	c->_fastMath = _fastMath;
	c->_mathMode = _mathMode;
	c->_fpFuncs = _fpFuncs;
	c->_enableLogging = _enableLogging;
	c->_languageVersion = _languageVersion;
	c->_maxTotalThreads = _maxTotalThreads;
	c->_requiredThreads = _requiredThreads;
	return c;
}
- (BOOL)fastMathEnabled { return _fastMath; }
- (void)setFastMathEnabled:(BOOL)enabled { _fastMath = enabled; }
- (long)mathMode { return _mathMode; }
- (void)setMathMode:(long)mode { _mathMode = mode; }
- (long)mathFloatingPointFunctions { return _fpFuncs; }
- (void)setMathFloatingPointFunctions:(long)funcs { _fpFuncs = funcs; }
- (BOOL)enableLogging { return _enableLogging; }
- (void)setEnableLogging:(BOOL)enabled { _enableLogging = enabled; }
- (unsigned long)languageVersion { return _languageVersion; }
- (void)setLanguageVersion:(unsigned long)ver { _languageVersion = ver; }
- (unsigned long)maxTotalThreadsPerThreadgroup { return _maxTotalThreads; }
- (void)setMaxTotalThreadsPerThreadgroup:(unsigned long)n { _maxTotalThreads = n; }
- (TestMTLSize)requiredThreadsPerThreadgroup { return _requiredThreads; }
- (void)setRequiredThreadsPerThreadgroup:(TestMTLSize)sz { _requiredThreads = sz; }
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
	assert(strcmp(angle_metal_compat_version(), "0.1.4") == 0);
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
	id dev_intel_mac2 = make_mock_device("MTLIGAccelDevice", YES, YES);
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

	// Native Mac2 GPUs (AMD dGPU and Skylake+ Intel): unaffected for every caller.
	assert(p_chrome(dev_amd, kFamilyMac2) == YES);
	assert(p_xul(dev_amd, kFamilyMac2) == YES);
	assert(p_webgpu(dev_amd, kFamilyMac2) == YES);
	assert(direct_self_query(dev_amd, kFamilyMac2) == YES);
	assert(direct_self_query(dev_intel_mac2, kFamilyMac2) == YES);

	// Unclassified device & non-Mac1 device: never promoted.
	assert(p_chrome(dev_other, kFamilyMac2) == NO);
	assert(p_angle(dev_other, kFamilyMac2) == NO);
	assert(p_chrome(dev_broken, kFamilyMac2) == NO);
	assert(p_angle(dev_broken, kFamilyMac2) == NO);

	// 7. Device-scoped MSL shader rewriting in newLibraryWithSource: (sync & async).
	NSString *webgl_shader =
		@"#include <metal_stdlib>\n"
		 "[[max_total_threads_per_threadgroup(64)]]\n"
		 "vertex metal::float4 main0(constant uint &u [[buffer(0)]]) {\n"
		 "  return metal::unpack_snorm4x8_to_float(u) + metal::unpack_unorm4x8_to_float(u);\n"
		 "}\n";
	NSString *plain_shader =
		@"#include <metal_stdlib>\n"
		 "vertex metal::float4 vmain() { return metal::float4(1.0f); }\n";

	// 7a. Intel Mac1 (Haswell/Ivy/Broadwell): rewrites BOTH unpack_4x8 and strips max_total_threads.
	NSError *err = nil;
	id sync_intel = [dev_intel newLibraryWithSource:webgl_shader options:nil error:&err];
	assert(sync_intel != nil && err == nil);
	NSString *seen_intel = [dev_intel lastSyncSource];
	assert(seen_intel != webgl_shader);
	assert([seen_intel rangeOfString:@"_amf_unpack_snorm4x8_to_float(u)"].location != NSNotFound);
	assert([seen_intel rangeOfString:@"_amf_unpack_unorm4x8_to_float(u)"].location != NSNotFound);
	assert([seen_intel rangeOfString:@"metal::unpack_snorm4x8_to_float"].location == NSNotFound);
	assert([seen_intel rangeOfString:@"max_total_threads_per_threadgroup"].location == NSNotFound);
	[sync_intel release];

	__block BOOL async_called = NO;
	[dev_intel newLibraryWithSource:webgl_shader options:nil completionHandler:^(id lib, NSError *aerr) {
		assert(lib != nil && aerr == nil);
		async_called = YES;
	}];
	assert(async_called == YES);
	NSString *seen_intel_async = [dev_intel lastAsyncSource];
	assert([seen_intel_async rangeOfString:@"_amf_unpack_snorm4x8_to_float(u)"].location != NSNotFound);
	assert([seen_intel_async rangeOfString:@"max_total_threads_per_threadgroup"].location == NSNotFound);

	// 7b. Fast path: unchanged shader passes exact original NSString pointer through.
	id sync_plain = [dev_intel newLibraryWithSource:plain_shader options:nil error:&err];
	assert(sync_plain == plain_shader);
	assert([dev_intel lastSyncSource] == plain_shader);
	[sync_plain release];

	// 7c. NVIDIA Kepler Mac1: strips max_total_threads_per_threadgroup ONLY (keeps unpack_snorm4x8).
	id sync_kepler = [dev_kepler newLibraryWithSource:webgl_shader options:nil error:&err];
	NSString *seen_kepler = [dev_kepler lastSyncSource];
	assert([seen_kepler rangeOfString:@"max_total_threads_per_threadgroup"].location == NSNotFound);
	assert([seen_kepler rangeOfString:@"metal::unpack_snorm4x8_to_float(u)"].location != NSNotFound);
	assert([seen_kepler rangeOfString:@"_amf_unpack_snorm4x8_to_float"].location == NSNotFound);
	[sync_kepler release];

	// 7d. Native Mac2 Intel (Skylake+), AMD, stub, and non-Mac1 devices: completely untouched.
	for (id untouched_dev in @[ dev_intel_mac2, dev_amd, dev_other, dev_broken ]) {
		id res = [untouched_dev newLibraryWithSource:webgl_shader options:nil error:&err];
		assert(res == webgl_shader);
		assert([untouched_dev lastSyncSource] == webgl_shader);
		[res release];
	}

	// 8. Conditional MTLCompileOptionsInternal macOS 13-15 property fallbacks.
	MockLegacyCompileOptions *legacy = [[MockLegacyCompileOptions alloc] init];
	SEL sel_set_mm = sel_registerName("setMathMode:");
	SEL sel_get_mm = sel_registerName("mathMode");
	SEL sel_set_fp = sel_registerName("setMathFloatingPointFunctions:");
	SEL sel_get_fp = sel_registerName("mathFloatingPointFunctions");
	SEL sel_set_opt = sel_registerName("setOptimizationLevel:");
	SEL sel_get_opt = sel_registerName("optimizationLevel");
	SEL sel_set_mtt = sel_registerName("setMaxTotalThreadsPerThreadgroup:");
	SEL sel_get_mtt = sel_registerName("maxTotalThreadsPerThreadgroup");
	SEL sel_set_log = sel_registerName("setEnableLogging:");
	SEL sel_get_log = sel_registerName("enableLogging");
	SEL sel_set_undef = sel_registerName("setAllowReferencingUndefinedSymbols:");
	SEL sel_get_undef = sel_registerName("allowReferencingUndefinedSymbols");
	SEL sel_set_vis = sel_registerName("setCompileSymbolVisibility:");
	SEL sel_get_vis = sel_registerName("compileSymbolVisibility");
	SEL sel_set_req = sel_registerName("setRequiredThreadsPerThreadgroup:");
	SEL sel_get_req = sel_registerName("requiredThreadsPerThreadgroup");

	assert([legacy respondsToSelector:sel_set_mm]);
	assert([legacy respondsToSelector:sel_get_mm]);
	assert([legacy respondsToSelector:sel_set_fp]);
	assert([legacy respondsToSelector:sel_get_fp]);
	assert([legacy respondsToSelector:sel_set_opt]);
	assert([legacy respondsToSelector:sel_get_opt]);
	assert([legacy respondsToSelector:sel_set_mtt]);
	assert([legacy respondsToSelector:sel_get_mtt]);
	assert([legacy respondsToSelector:sel_set_log]);
	assert([legacy respondsToSelector:sel_get_log]);
	assert([legacy respondsToSelector:sel_set_undef]);
	assert([legacy respondsToSelector:sel_get_undef]);
	assert([legacy respondsToSelector:sel_set_vis]);
	assert([legacy respondsToSelector:sel_get_vis]);
	assert([legacy respondsToSelector:sel_set_req]);
	assert([legacy respondsToSelector:sel_get_req]);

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

	((void (*)(id, SEL, long))objc_msgSend)(legacy, sel_set_opt, 1L);
	assert(((long (*)(id, SEL))objc_msgSend)(legacy, sel_get_opt) == 0L);

	((void (*)(id, SEL, unsigned long))objc_msgSend)(legacy, sel_set_mtt, 256UL);
	assert(((unsigned long (*)(id, SEL))objc_msgSend)(legacy, sel_get_mtt) == 0UL);

	((void (*)(id, SEL, BOOL))objc_msgSend)(legacy, sel_set_log, YES);
	assert(((BOOL (*)(id, SEL))objc_msgSend)(legacy, sel_get_log) == NO);

	((void (*)(id, SEL, BOOL))objc_msgSend)(legacy, sel_set_undef, YES);
	assert(((BOOL (*)(id, SEL))objc_msgSend)(legacy, sel_get_undef) == NO);

	((void (*)(id, SEL, long))objc_msgSend)(legacy, sel_set_vis, 1L);
	assert(((long (*)(id, SEL))objc_msgSend)(legacy, sel_get_vis) == 0L);

	TestMTLSize req_in = { 64, 4, 1 };
	((void (*)(id, SEL, TestMTLSize))objc_msgSend)(legacy, sel_set_req, req_in);
#if defined(__x86_64__)
	TestMTLSize req_out = ((TestMTLSize (*)(id, SEL))objc_msgSend_stret)(legacy, sel_get_req);
#else
	TestMTLSize req_out = ((TestMTLSize (*)(id, SEL))objc_msgSend)(legacy, sel_get_req);
#endif
	assert(req_out.width == 0 && req_out.height == 0 && req_out.depth == 0);

	// Native macOS 15+ compile options class must keep its original methods intact.
	MockNativeCompileOptions *native_opts = [[MockNativeCompileOptions alloc] init];
	[native_opts setMathMode:1L];
	[native_opts setMathFloatingPointFunctions:1L];
	[native_opts setEnableLogging:YES];
	[native_opts setLanguageVersion:0x30002UL]; // MTLLanguageVersion3_2
	[native_opts setMaxTotalThreadsPerThreadgroup:64UL];
	TestMTLSize native_sz = { 32, 8, 2 };
	[native_opts setRequiredThreadsPerThreadgroup:native_sz];
	assert([native_opts mathMode] == 1L);
	assert([native_opts mathFloatingPointFunctions] == 1L);
	assert([native_opts enableLogging] == YES);
	TestMTLSize native_out = [native_opts requiredThreadsPerThreadgroup];
	assert(native_out.width == 32 && native_out.height == 8 && native_out.depth == 2);

	// 8b. Compile-options sanitization on Mac1 devices (clamps MSL > 3.1 to 3.1, clears
	// maxTotalThreadsPerThreadgroup and requiredThreadsPerThreadgroup on copy without mutating caller).
	{
		id res_i = [dev_intel newLibraryWithSource:plain_shader options:native_opts error:&err];
		assert(res_i == plain_shader);
		MockNativeCompileOptions *seen_opts = [dev_intel lastSyncOptions];
		assert(seen_opts != native_opts);
		assert([seen_opts languageVersion] == 0x30001UL);
		assert([seen_opts maxTotalThreadsPerThreadgroup] == 0UL);
		TestMTLSize seen_req = [seen_opts requiredThreadsPerThreadgroup];
		assert(seen_req.width == 0 && seen_req.height == 0 && seen_req.depth == 0);
		// Caller options must remain unmutated.
		assert([native_opts languageVersion] == 0x30002UL);
		assert([native_opts maxTotalThreadsPerThreadgroup] == 64UL);
		TestMTLSize orig_req = [native_opts requiredThreadsPerThreadgroup];
		assert(orig_req.width == 32 && orig_req.height == 8 && orig_req.depth == 2);
		[res_i release];

		// Async path & Kepler Mac1 device must also sanitize without mutating caller options.
		__block BOOL async_opts_called = NO;
		[dev_kepler newLibraryWithSource:plain_shader options:native_opts completionHandler:^(id lib, NSError *aerr) {
			assert(lib == plain_shader && aerr == nil);
			async_opts_called = YES;
		}];
		assert(async_opts_called == YES);
		MockNativeCompileOptions *seen_kepler_async = [dev_kepler lastAsyncOptions];
		assert(seen_kepler_async != native_opts);
		assert([seen_kepler_async languageVersion] == 0x30001UL);
		assert([seen_kepler_async maxTotalThreadsPerThreadgroup] == 0UL);
		TestMTLSize seen_kreq = [seen_kepler_async requiredThreadsPerThreadgroup];
		assert(seen_kreq.width == 0 && seen_kreq.height == 0 && seen_kreq.depth == 0);

		// Individual field sanitization (requiredThreadsPerThreadgroup only).
		MockNativeCompileOptions *req_only = [[MockNativeCompileOptions alloc] init];
		[req_only setLanguageVersion:0x30001UL];
		[req_only setRequiredThreadsPerThreadgroup:(TestMTLSize){ 8, 8, 1 }];
		id res_req = [dev_intel newLibraryWithSource:plain_shader options:req_only error:&err];
		MockNativeCompileOptions *seen_req_only = [dev_intel lastSyncOptions];
		assert(seen_req_only != req_only);
		TestMTLSize ro_after = [seen_req_only requiredThreadsPerThreadgroup];
		assert(ro_after.width == 0 && ro_after.height == 0 && ro_after.depth == 0);
		assert([req_only requiredThreadsPerThreadgroup].width == 8);
		[res_req release];
		[req_only release];

		// Non-NSCopying options (inherits -[NSObject copy] without copyWithZone:) must not crash.
		[legacy setLanguageVersion:0x30002UL];
		id res_noncopy = [dev_intel newLibraryWithSource:plain_shader options:legacy error:&err];
		assert([dev_intel lastSyncOptions] == legacy);
		[res_noncopy release];

		// Fast path: already-valid options pass exact pointer through.
		MockNativeCompileOptions *ok_opts = [[MockNativeCompileOptions alloc] init];
		[ok_opts setLanguageVersion:0x30001UL];
		id res_ok = [dev_intel newLibraryWithSource:plain_shader options:ok_opts error:&err];
		assert([dev_intel lastSyncOptions] == ok_opts);
		[res_ok release];
		[ok_opts release];

		// Native Mac2 device must NOT have options sanitized.
		id res_amd = [dev_amd newLibraryWithSource:plain_shader options:native_opts error:&err];
		assert([dev_amd lastSyncOptions] == native_opts);
		[res_amd release];
	}

	// 9. Hot-path cache stability under multi-threaded concurrency and dyld image unloads.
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
	[dev_intel_mac2 release];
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
