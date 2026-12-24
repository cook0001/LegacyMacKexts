// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "angle_metal_compat.h"
#include "angle_policy.h"

#include <dlfcn.h>
#include <objc/message.h>
#include <objc/objc.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define AMF_STR_INNER(x) #x
#define AMF_STR(x) AMF_STR_INNER(x)

#ifndef MODULE_VERSION
#define MODULE_VERSION 0.1.0
#endif

enum {
	kMtlGpuFamilyMac1 = 2001L,
	kMtlGpuFamilyMac2 = 2002L,
	kMtlMathModeSafe = 0L,
	kMtlMathModeFast = 2L,
	kMtlMathFloatingPointFunctionsFast = 0L,
};

typedef BOOL (*SupportsFamilyMsgSendFn)(id, SEL, long);
typedef void (*SetBoolMsgSendFn)(id, SEL, BOOL);
typedef BOOL (*GetBoolMsgSendFn)(id, SEL);

static pthread_mutex_t g_install_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool g_installed = false;
static atomic_bool g_debug_enabled = false;
static atomic_uint_fast64_t g_promoted_calls = 0;
static atomic_uint_fast64_t g_blocked_calls = 0;

static SEL g_orig_supports_family_sel = NULL;
static SEL g_fast_math_getter_sel = NULL;
static SEL g_fast_math_setter_sel = NULL;

static bool env_flag_enabled(const char *name) {
	const char *val = getenv(name);
	return val != NULL && val[0] == '1' && val[1] == '\0';
}

static void init_selectors_locked(void) {
	if (g_orig_supports_family_sel == NULL)
		g_orig_supports_family_sel = sel_registerName("_amf_orig_supportsFamily:");
	if (g_fast_math_getter_sel == NULL)
		g_fast_math_getter_sel = sel_registerName("fastMathEnabled");
	if (g_fast_math_setter_sel == NULL)
		g_fast_math_setter_sel = sel_registerName("setFastMathEnabled:");
}

static void log_family_decision(const char *cls_name, const char *caller_path, bool promoted) {
	if (!atomic_load_explicit(&g_debug_enabled, memory_order_relaxed))
		return;
	atomic_uint_fast64_t *counter = promoted ? &g_promoted_calls : &g_blocked_calls;
	const uint64_t n = atomic_fetch_add_explicit(counter, 1, memory_order_relaxed) + 1;
	if (angle_should_log_milestone(n)) {
		fprintf(
			stderr,
			"[AngleMetalCompat] supportsFamily:Mac2 %s #%llu device=%s caller=%s\n",
			promoted ? "ALLOW" : "DENY",
			(unsigned long long)n,
			cls_name != NULL ? cls_name : "(null)",
			caller_path != NULL ? angle_path_basename(caller_path) : "(unknown)"
		);
	}
}

__attribute__((noinline))
static BOOL angle_supports_family(id self, SEL _cmd, long family) {
	void *caller_pc = __builtin_return_address(0);
	(void)_cmd;

	SupportsFamilyMsgSendFn call_orig = (SupportsFamilyMsgSendFn)objc_msgSend;
	const BOOL native_result = call_orig(self, g_orig_supports_family_sel, family);
	if (native_result || family != kMtlGpuFamilyMac2)
		return native_result;

	// Never promote a device that does not natively report MTLGPUFamilyMac1.
	if (!call_orig(self, g_orig_supports_family_sel, kMtlGpuFamilyMac1))
		return NO;

	const char *cls_name = object_getClassName(self);
	const AngleDeviceKind kind = angle_classify_device_class(cls_name);
	if (kind == ANGLE_DEVICE_OTHER)
		return NO;

	Dl_info info;
	info.dli_fname = NULL;
	if (dladdr(caller_pc, &info) != 0 && angle_is_angle_caller_image(info.dli_fname)) {
		log_family_decision(cls_name, info.dli_fname, true);
		return YES;
	}

	log_family_decision(cls_name, info.dli_fname, false);
	return NO;
}

static void angle_set_math_mode(id self, SEL _cmd, long mode) {
	(void)_cmd;
	Class cls = object_getClass(self);
	if (cls != Nil && class_getInstanceMethod(cls, g_fast_math_setter_sel) != NULL) {
		((SetBoolMsgSendFn)objc_msgSend)(
			self,
			g_fast_math_setter_sel,
			mode == kMtlMathModeFast ? YES : NO
		);
	}
}

static long angle_get_math_mode(id self, SEL _cmd) {
	(void)_cmd;
	Class cls = object_getClass(self);
	if (cls != Nil && class_getInstanceMethod(cls, g_fast_math_getter_sel) != NULL) {
		const BOOL fast = ((GetBoolMsgSendFn)objc_msgSend)(self, g_fast_math_getter_sel);
		return fast ? kMtlMathModeFast : kMtlMathModeSafe;
	}
	return kMtlMathModeSafe;
}

static void angle_set_math_fp_functions(id self, SEL _cmd, long funcs) {
	(void)self;
	(void)_cmd;
	(void)funcs;
}

static long angle_get_math_fp_functions(id self, SEL _cmd) {
	(void)self;
	(void)_cmd;
	return kMtlMathFloatingPointFunctionsFast;
}

static void install_missing_method(Class cls, const char *sel_name, IMP imp, const char *encoding) {
	SEL sel = sel_registerName(sel_name);
	if (class_getInstanceMethod(cls, sel) == NULL)
		(void)class_addMethod(cls, sel, imp, encoding);
}

static bool swizzle_device_class_locked(const char *device_class_name) {
	if (device_class_name == NULL || device_class_name[0] == '\0')
		return false;

	Class cls = objc_getClass(device_class_name);
	if (cls == Nil)
		return false;

	if (class_getInstanceMethod(cls, g_orig_supports_family_sel) != NULL)
		return true;

	SEL sf_sel = sel_registerName("supportsFamily:");
	Method m = class_getInstanceMethod(cls, sf_sel);
	if (m == NULL)
		return false;

	IMP orig_imp = method_getImplementation(m);
	if (orig_imp == NULL)
		return false;

	const char *encoding = method_getTypeEncoding(m);
	if (encoding == NULL)
		encoding = "c@:q";

	if (!class_addMethod(cls, g_orig_supports_family_sel, orig_imp, encoding))
		return false;

	if (!class_addMethod(cls, sf_sel, (IMP)angle_supports_family, encoding))
		(void)method_setImplementation(m, (IMP)angle_supports_family);

	return true;
}

static void install_compile_options_shims_locked(const char *compile_options_class_name) {
	if (compile_options_class_name == NULL || compile_options_class_name[0] == '\0')
		return;

	Class co_cls = objc_getClass(compile_options_class_name);
	if (co_cls == Nil)
		return;

	// Only add macOS 15+ math properties when absent (e.g. legacy Ventura 13.2.1
	// MetalOld.dylib running on Sequoia+); native macOS 15+ Metal.framework is untouched.
	install_missing_method(co_cls, "setMathMode:", (IMP)angle_set_math_mode, "v@:q");
	install_missing_method(co_cls, "mathMode", (IMP)angle_get_math_mode, "q@:");
	install_missing_method(
		co_cls,
		"setMathFloatingPointFunctions:",
		(IMP)angle_set_math_fp_functions,
		"v@:q"
	);
	install_missing_method(
		co_cls,
		"mathFloatingPointFunctions",
		(IMP)angle_get_math_fp_functions,
		"q@:"
	);
}

static void apply_angle_env_defaults_locked(void) {
	(void)setenv("ANGLE_FEATURE_OVERRIDES_DISABLED", kAngleDisabledFeaturesDefault, 0);
	(void)setenv("ANGLE_FEATURE_OVERRIDES_ENABLED", kAngleEnabledFeaturesDefault, 0);
}

bool angle_metal_compat_install_for_classes(
	const char *proc_name,
	const char *device_class_name,
	const char *compile_options_class_name
) {
	if (env_flag_enabled(ANGLE_METAL_COMPAT_DISABLE_ENV))
		return false;

	if (!angle_is_metal_compat_process(proc_name))
		return false;

	pthread_mutex_lock(&g_install_lock);
	atomic_store_explicit(
		&g_debug_enabled,
		env_flag_enabled(ANGLE_METAL_COMPAT_DEBUG_ENV),
		memory_order_relaxed
	);
	init_selectors_locked();

	const bool swizzled = swizzle_device_class_locked(device_class_name);
	if (swizzled) {
		apply_angle_env_defaults_locked();
		install_compile_options_shims_locked(compile_options_class_name);
	}

	pthread_mutex_unlock(&g_install_lock);
	return swizzled;
}

bool angle_metal_compat_install_for_process(const char *proc_name) {
	const bool ok = angle_metal_compat_install_for_classes(
		proc_name,
		"_MTLDevice",
		"MTLCompileOptionsInternal"
	);
	if (ok)
		atomic_store_explicit(&g_installed, true, memory_order_release);
	return ok;
}

bool angle_metal_compat_is_installed(void) {
	return atomic_load_explicit(&g_installed, memory_order_acquire);
}

const char *angle_metal_compat_version(void) {
	return AMF_STR(MODULE_VERSION);
}

__attribute__((constructor))
static void angle_metal_compat_constructor(void) {
	(void)angle_metal_compat_install_for_process(getprogname());
}
