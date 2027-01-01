// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "angle_metal_compat.h"
#include "angle_policy.h"
#include "angle_shader.h"

#include <dlfcn.h>
#include <mach-o/dyld.h>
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
#define MODULE_VERSION 0.1.4
#endif

enum {
	kMtlGpuFamilyMac1 = 2001L,
	kMtlGpuFamilyMac2 = 2002L,
	kMtlLanguageVersion3_1 = 0x30001UL,
	kMtlMathModeSafe = 0L,
	kMtlMathModeFast = 2L,
	kMtlMathFloatingPointFunctionsFast = 0L,
	kNsUtf8StringEncoding = 4UL,
	kCallerCacheShift = 7,
	kCallerCacheSize = 1 << kCallerCacheShift,
	kCallerCacheMask = kCallerCacheSize - 1,
};

// Matches Metal's 24-byte MTLSize struct ({?=QQQ} on x86_64).
typedef struct AngleMTLSize {
	uint64_t width;
	uint64_t height;
	uint64_t depth;
} AngleMTLSize;

// Packed 64-bit cache entry layout (used when caller_pc fits in a 48-bit user VA):
//   bits  0..47 : caller_pc (non-zero 48-bit address)
//   bits 48..62 : 15-bit unload epoch (1..0x7FFF, bumped on every dyld remove_image)
//   bit  63     : allowed (1 = ANGLE/WebCore/Chromium caller, 0 = denied caller)
#define kCallerPcMask   ((uint64_t)0x0000FFFFFFFFFFFFULL)
#define kCallerTagMask  ((uint64_t)0x7FFFFFFFFFFFFFFFULL)
#define kCallerAllowBit ((uint64_t)1ULL << 63)
#define kCallerMaxEpoch ((uint64_t)0x7FFFULL)

typedef BOOL (*SupportsFamilyMsgSendFn)(id, SEL, long);
typedef void (*SetBoolMsgSendFn)(id, SEL, BOOL);
typedef BOOL (*GetBoolMsgSendFn)(id, SEL);
typedef unsigned long (*GetUlongMsgSendFn)(id, SEL);
typedef void (*SetUlongMsgSendFn)(id, SEL, unsigned long);
typedef AngleMTLSize (*GetMtlSizeMsgSendFn)(id, SEL);
typedef void (*SetMtlSizeMsgSendFn)(id, SEL, AngleMTLSize);
typedef id (*CopyMsgSendFn)(id, SEL);
typedef id (*NewLibrarySyncMsgSendFn)(id, SEL, id, id, id *);
typedef void (*NewLibraryAsyncMsgSendFn)(id, SEL, id, id, id);
typedef const char *(*Utf8StringMsgSendFn)(id, SEL);
typedef id (*AllocMsgSendFn)(Class, SEL);
typedef id (*InitWithBytesMsgSendFn)(id, SEL, const void *, unsigned long, unsigned long);
typedef void (*ReleaseMsgSendFn)(id, SEL);
typedef const char *(*DyldImagePathFn)(const void *);

static pthread_mutex_t g_install_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool g_installed = false;
static atomic_bool g_debug_enabled = false;
static atomic_uint_fast64_t g_promoted_calls = 0;
static atomic_uint_fast64_t g_blocked_calls = 0;
static atomic_uint_fast64_t g_rewritten_shaders = 0;
static atomic_uint_fast64_t g_sanitized_options = 0;
static atomic_uint_fast64_t g_unload_epoch = 1;
static atomic_uint_fast64_t g_caller_cache[kCallerCacheSize];
static DyldImagePathFn g_dyld_image_path_fn = NULL;
static bool g_dyld_callbacks_initialized = false;

static SEL g_orig_supports_family_sel = NULL;
static SEL g_orig_new_lib_sync_sel = NULL;
static SEL g_orig_new_lib_async_sel = NULL;
static SEL g_fast_math_getter_sel = NULL;
static SEL g_fast_math_setter_sel = NULL;
static SEL g_lang_ver_getter_sel = NULL;
static SEL g_lang_ver_setter_sel = NULL;
static SEL g_max_threads_getter_sel = NULL;
static SEL g_max_threads_setter_sel = NULL;
static SEL g_req_threads_getter_sel = NULL;
static SEL g_req_threads_setter_sel = NULL;
static SEL g_copy_sel = NULL;
static SEL g_copy_with_zone_sel = NULL;
static SEL g_utf8_string_sel = NULL;
static SEL g_alloc_sel = NULL;
static SEL g_init_bytes_sel = NULL;
static SEL g_release_sel = NULL;

static void on_image_removed(const struct mach_header *mh, intptr_t vmaddr_slide) {
	(void)mh;
	(void)vmaddr_slide;
	// Bump epoch before clearing slots so any concurrent miss lookup either aborts
	// its store or tags it with a superseded epoch that readers will ignore.
	atomic_fetch_add_explicit(&g_unload_epoch, 1, memory_order_acq_rel);
	for (size_t i = 0; i < kCallerCacheSize; ++i)
		atomic_store_explicit(&g_caller_cache[i], 0, memory_order_release);
}

static void init_dyld_lookup_locked(void) {
	if (g_dyld_callbacks_initialized)
		return;
	g_dyld_callbacks_initialized = true;
	// dyld_image_path_containing_address skips dladdr()'s expensive findClosestSymbol
	// lookup; resolved dynamically so absent symbols fall back to dladdr().
	void *sym = dlsym(RTLD_DEFAULT, "dyld_image_path_containing_address");
	g_dyld_image_path_fn = (DyldImagePathFn)sym;
	_dyld_register_func_for_remove_image(on_image_removed);
}

static const char *resolve_caller_image_path(const void *caller_pc) {
	if (caller_pc == NULL)
		return NULL;
	DyldImagePathFn path_fn = g_dyld_image_path_fn;
	if (path_fn != NULL)
		return path_fn(caller_pc);
	Dl_info info;
	info.dli_fname = NULL;
	return dladdr(caller_pc, &info) != 0 ? info.dli_fname : NULL;
}

static size_t caller_cache_slot(uint64_t pc_val) {
	uint64_t h = pc_val * 11400714819323198485ULL;
	return (size_t)((h >> (64 - kCallerCacheShift)) & kCallerCacheMask);
}

static bool is_angle_caller_cached(const void *caller_pc, const char **out_path_if_resolved) {
	const uint64_t pc_val = (uint64_t)(uintptr_t)caller_pc;
	if (pc_val != 0 && pc_val <= kCallerPcMask) {
		const uint64_t epoch = atomic_load_explicit(&g_unload_epoch, memory_order_acquire);
		if (epoch <= kCallerMaxEpoch) {
			const size_t slot = caller_cache_slot(pc_val);
			const uint64_t expected_tag = (epoch << 48) | pc_val;
			const uint64_t entry = atomic_load_explicit(&g_caller_cache[slot], memory_order_relaxed);
			if ((entry & kCallerTagMask) == expected_tag) {
				if (out_path_if_resolved != NULL)
					*out_path_if_resolved = NULL;
				return (entry & kCallerAllowBit) != 0;
			}

			const char *image_path = resolve_caller_image_path(caller_pc);
			const bool allowed = angle_is_angle_caller_image(image_path);
			if (out_path_if_resolved != NULL)
				*out_path_if_resolved = image_path;

			if (atomic_load_explicit(&g_unload_epoch, memory_order_acquire) == epoch) {
				const uint64_t packed = expected_tag | (allowed ? kCallerAllowBit : 0ULL);
				atomic_store_explicit(&g_caller_cache[slot], packed, memory_order_release);
			}
			return allowed;
		}
	}

	const char *image_path = resolve_caller_image_path(caller_pc);
	if (out_path_if_resolved != NULL)
		*out_path_if_resolved = image_path;
	return angle_is_angle_caller_image(image_path);
}

static bool env_flag_enabled(const char *name) {
	const char *val = getenv(name);
	return val != NULL && val[0] == '1' && val[1] == '\0';
}

static void init_selectors_locked(void) {
	if (g_orig_supports_family_sel == NULL)
		g_orig_supports_family_sel = sel_registerName("_amf_orig_supportsFamily:");
	if (g_orig_new_lib_sync_sel == NULL)
		g_orig_new_lib_sync_sel = sel_registerName("_amf_orig_newLibraryWithSource:options:error:");
	if (g_orig_new_lib_async_sel == NULL)
		g_orig_new_lib_async_sel = sel_registerName("_amf_orig_newLibraryWithSource:options:completionHandler:");
	if (g_fast_math_getter_sel == NULL)
		g_fast_math_getter_sel = sel_registerName("fastMathEnabled");
	if (g_fast_math_setter_sel == NULL)
		g_fast_math_setter_sel = sel_registerName("setFastMathEnabled:");
	if (g_lang_ver_getter_sel == NULL)
		g_lang_ver_getter_sel = sel_registerName("languageVersion");
	if (g_lang_ver_setter_sel == NULL)
		g_lang_ver_setter_sel = sel_registerName("setLanguageVersion:");
	if (g_max_threads_getter_sel == NULL)
		g_max_threads_getter_sel = sel_registerName("maxTotalThreadsPerThreadgroup");
	if (g_max_threads_setter_sel == NULL)
		g_max_threads_setter_sel = sel_registerName("setMaxTotalThreadsPerThreadgroup:");
	if (g_req_threads_getter_sel == NULL)
		g_req_threads_getter_sel = sel_registerName("requiredThreadsPerThreadgroup");
	if (g_req_threads_setter_sel == NULL)
		g_req_threads_setter_sel = sel_registerName("setRequiredThreadsPerThreadgroup:");
	if (g_copy_sel == NULL)
		g_copy_sel = sel_registerName("copy");
	if (g_copy_with_zone_sel == NULL)
		g_copy_with_zone_sel = sel_registerName("copyWithZone:");
	if (g_utf8_string_sel == NULL)
		g_utf8_string_sel = sel_registerName("UTF8String");
	if (g_alloc_sel == NULL)
		g_alloc_sel = sel_registerName("alloc");
	if (g_init_bytes_sel == NULL)
		g_init_bytes_sel = sel_registerName("initWithBytes:length:encoding:");
	if (g_release_sel == NULL)
		g_release_sel = sel_registerName("release");
	init_dyld_lookup_locked();
}

static void log_family_decision(
	const char *cls_name,
	const void *caller_pc,
	const char *resolved_path,
	bool promoted
) {
	if (!atomic_load_explicit(&g_debug_enabled, memory_order_relaxed))
		return;
	atomic_uint_fast64_t *counter = promoted ? &g_promoted_calls : &g_blocked_calls;
	const uint64_t n = atomic_fetch_add_explicit(counter, 1, memory_order_relaxed) + 1;
	if (angle_should_log_milestone(n)) {
		const char *caller_path = resolved_path != NULL
			? resolved_path
			: resolve_caller_image_path(caller_pc);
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

static void log_shader_rewrite(const char *cls_name, unsigned int applied_flags, bool async_call) {
	if (!atomic_load_explicit(&g_debug_enabled, memory_order_relaxed))
		return;
	const uint64_t n = atomic_fetch_add_explicit(&g_rewritten_shaders, 1, memory_order_relaxed) + 1;
	if (angle_should_log_milestone(n)) {
		fprintf(
			stderr,
			"[AngleMetalCompat] rewriteShader(%s) #%llu device=%s flags=0x%x\n",
			async_call ? "async" : "sync",
			(unsigned long long)n,
			cls_name != NULL ? cls_name : "(null)",
			applied_flags
		);
	}
}

static void log_options_sanitized(const char *cls_name, bool async_call) {
	if (!atomic_load_explicit(&g_debug_enabled, memory_order_relaxed))
		return;
	const uint64_t n = atomic_fetch_add_explicit(&g_sanitized_options, 1, memory_order_relaxed) + 1;
	if (angle_should_log_milestone(n)) {
		fprintf(
			stderr,
			"[AngleMetalCompat] sanitizeOptions(%s) #%llu device=%s\n",
			async_call ? "async" : "sync",
			(unsigned long long)n,
			cls_name != NULL ? cls_name : "(null)"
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

	const char *resolved_path = NULL;
	const bool allowed = is_angle_caller_cached(caller_pc, &resolved_path);
	log_family_decision(cls_name, caller_pc, resolved_path, allowed);
	return allowed ? YES : NO;
}

__attribute__((noinline))
static unsigned int shader_rewrite_flags_for_device(id self, const char **out_cls_name) {
	const char *cls_name = object_getClassName(self);
	if (out_cls_name != NULL)
		*out_cls_name = cls_name;

	const AngleDeviceKind kind = angle_classify_device_class(cls_name);
	if (kind == ANGLE_DEVICE_OTHER)
		return ANGLE_SHADER_REWRITE_NONE;

	// Only apply legacy compiler workarounds on Mac1 devices that do NOT natively
	// support MTLGPUFamilyMac2 (leaves Skylake+ Intel, AMD, and Apple Silicon untouched).
	SupportsFamilyMsgSendFn call_orig = (SupportsFamilyMsgSendFn)objc_msgSend;
	if (call_orig(self, g_orig_supports_family_sel, kMtlGpuFamilyMac2))
		return ANGLE_SHADER_REWRITE_NONE;
	if (!call_orig(self, g_orig_supports_family_sel, kMtlGpuFamilyMac1))
		return ANGLE_SHADER_REWRITE_NONE;

	if (kind == ANGLE_DEVICE_INTEL_MAC1) {
		return ANGLE_SHADER_REWRITE_UNPACK_4X8 | ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS;
	}
	if (kind == ANGLE_DEVICE_KEPLER) {
		return ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS;
	}
	return ANGLE_SHADER_REWRITE_NONE;
}

// Returns a newly retained (+1) NSString if source was rewritten, or nil if unchanged.
// Uses pure ObjC runtime calls to keep linkage restricted to libobjc + libSystem.
static id create_rewritten_nsstring(
	id source,
	unsigned int flags,
	unsigned int *out_applied
) {
	if (source == nil || flags == ANGLE_SHADER_REWRITE_NONE)
		return nil;

	const char *utf8 = ((Utf8StringMsgSendFn)objc_msgSend)(source, g_utf8_string_sel);
	if (utf8 == NULL)
		return nil;

	size_t out_len = 0;
	unsigned int applied = ANGLE_SHADER_REWRITE_NONE;
	char *rewritten = angle_rewrite_metal_shader_source(utf8, flags, &out_len, &applied);
	if (rewritten == NULL)
		return nil;

	Class nsstring_cls = objc_getClass("NSString");
	id obj = nil;
	if (nsstring_cls != Nil) {
		id allocated = ((AllocMsgSendFn)objc_msgSend)(nsstring_cls, g_alloc_sel);
		if (allocated != nil) {
			obj = ((InitWithBytesMsgSendFn)objc_msgSend)(
				allocated,
				g_init_bytes_sel,
				rewritten,
				(unsigned long)out_len,
				kNsUtf8StringEncoding
			);
		}
	}
	free(rewritten);

	if (obj != nil && out_applied != NULL)
		*out_applied = applied;
	return obj;
}

// Returns a newly retained (+1) sanitized copy of options if any 3802-incompatible
// setting (languageVersion > 3.1, or non-zero maxTotalThreadsPerThreadgroup /
// requiredThreadsPerThreadgroup) was adjusted, or nil when options can be passed as-is.
static id create_sanitized_compile_options(id options, unsigned int flags) {
	if (options == nil || flags == ANGLE_SHADER_REWRITE_NONE)
		return nil;

	Class cls = object_getClass(options);
	// Check copyWithZone: (NSCopying), not copy, because NSObject implements -copy
	// unconditionally and throws NSInvalidArgumentException when copyWithZone: is absent.
	if (cls == Nil ||
	    class_getInstanceMethod(cls, g_copy_sel) == NULL ||
	    class_getInstanceMethod(cls, g_copy_with_zone_sel) == NULL) {
		return nil;
	}

	bool need_clamp_lang = false;
	if (class_getInstanceMethod(cls, g_lang_ver_getter_sel) != NULL &&
	    class_getInstanceMethod(cls, g_lang_ver_setter_sel) != NULL) {
		const unsigned long lang = ((GetUlongMsgSendFn)objc_msgSend)(options, g_lang_ver_getter_sel);
		if (lang > kMtlLanguageVersion3_1)
			need_clamp_lang = true;
	}

	bool need_clear_max_tg = false;
	bool need_clear_req_tg = false;
	if ((flags & ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS) != 0) {
		if (class_getInstanceMethod(cls, g_max_threads_getter_sel) != NULL &&
		    class_getInstanceMethod(cls, g_max_threads_setter_sel) != NULL) {
			const unsigned long mtg = ((GetUlongMsgSendFn)objc_msgSend)(options, g_max_threads_getter_sel);
			if (mtg != 0UL)
				need_clear_max_tg = true;
		}
		if (class_getInstanceMethod(cls, g_req_threads_getter_sel) != NULL &&
		    class_getInstanceMethod(cls, g_req_threads_setter_sel) != NULL) {
#if defined(__x86_64__)
			const AngleMTLSize rtg = ((GetMtlSizeMsgSendFn)objc_msgSend_stret)(options, g_req_threads_getter_sel);
#else
			const AngleMTLSize rtg = ((GetMtlSizeMsgSendFn)objc_msgSend)(options, g_req_threads_getter_sel);
#endif
			if (rtg.width != 0 || rtg.height != 0 || rtg.depth != 0)
				need_clear_req_tg = true;
		}
	}

	if (!need_clamp_lang && !need_clear_max_tg && !need_clear_req_tg)
		return nil;

	id copied = ((CopyMsgSendFn)objc_msgSend)(options, g_copy_sel);
	if (copied == nil)
		return nil;

	Class copy_cls = object_getClass(copied);
	if (copy_cls == Nil) {
		((ReleaseMsgSendFn)objc_msgSend)(copied, g_release_sel);
		return nil;
	}

	if (need_clamp_lang && class_getInstanceMethod(copy_cls, g_lang_ver_setter_sel) != NULL)
		((SetUlongMsgSendFn)objc_msgSend)(copied, g_lang_ver_setter_sel, kMtlLanguageVersion3_1);
	if (need_clear_max_tg && class_getInstanceMethod(copy_cls, g_max_threads_setter_sel) != NULL)
		((SetUlongMsgSendFn)objc_msgSend)(copied, g_max_threads_setter_sel, 0UL);
	if (need_clear_req_tg && class_getInstanceMethod(copy_cls, g_req_threads_setter_sel) != NULL) {
		AngleMTLSize zero = { 0, 0, 0 };
		((SetMtlSizeMsgSendFn)objc_msgSend)(copied, g_req_threads_setter_sel, zero);
	}
	return copied;
}

static id angle_new_library_with_source_sync(
	id self,
	SEL _cmd,
	id source,
	id options,
	id *error
) {
	(void)_cmd;
	const char *cls_name = NULL;
	const unsigned int flags = shader_rewrite_flags_for_device(self, &cls_name);
	unsigned int applied = ANGLE_SHADER_REWRITE_NONE;
	id rewritten = create_rewritten_nsstring(source, flags, &applied);
	id sanitized_opts = create_sanitized_compile_options(options, flags);
	if (rewritten != nil)
		log_shader_rewrite(cls_name, applied, false);
	if (sanitized_opts != nil)
		log_options_sanitized(cls_name, false);

	NewLibrarySyncMsgSendFn call_orig = (NewLibrarySyncMsgSendFn)objc_msgSend;
	id result = call_orig(
		self,
		g_orig_new_lib_sync_sel,
		rewritten != nil ? rewritten : source,
		sanitized_opts != nil ? sanitized_opts : options,
		error
	);
	if (rewritten != nil)
		((ReleaseMsgSendFn)objc_msgSend)(rewritten, g_release_sel);
	if (sanitized_opts != nil)
		((ReleaseMsgSendFn)objc_msgSend)(sanitized_opts, g_release_sel);
	return result;
}

static void angle_new_library_with_source_async(
	id self,
	SEL _cmd,
	id source,
	id options,
	id completion_handler
) {
	(void)_cmd;
	const char *cls_name = NULL;
	const unsigned int flags = shader_rewrite_flags_for_device(self, &cls_name);
	unsigned int applied = ANGLE_SHADER_REWRITE_NONE;
	id rewritten = create_rewritten_nsstring(source, flags, &applied);
	id sanitized_opts = create_sanitized_compile_options(options, flags);
	if (rewritten != nil)
		log_shader_rewrite(cls_name, applied, true);
	if (sanitized_opts != nil)
		log_options_sanitized(cls_name, true);

	NewLibraryAsyncMsgSendFn call_orig = (NewLibraryAsyncMsgSendFn)objc_msgSend;
	call_orig(
		self,
		g_orig_new_lib_async_sel,
		rewritten != nil ? rewritten : source,
		sanitized_opts != nil ? sanitized_opts : options,
		completion_handler
	);
	if (rewritten != nil)
		((ReleaseMsgSendFn)objc_msgSend)(rewritten, g_release_sel);
	if (sanitized_opts != nil)
		((ReleaseMsgSendFn)objc_msgSend)(sanitized_opts, g_release_sel);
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

static void angle_set_long_noop(id self, SEL _cmd, long val) {
	(void)self;
	(void)_cmd;
	(void)val;
}

static long angle_get_long_zero(id self, SEL _cmd) {
	(void)self;
	(void)_cmd;
	return kMtlMathFloatingPointFunctionsFast;
}

static void angle_set_ulong_noop(id self, SEL _cmd, unsigned long val) {
	(void)self;
	(void)_cmd;
	(void)val;
}

static unsigned long angle_get_ulong_zero(id self, SEL _cmd) {
	(void)self;
	(void)_cmd;
	return 0UL;
}

static void angle_set_bool_noop(id self, SEL _cmd, BOOL val) {
	(void)self;
	(void)_cmd;
	(void)val;
}

static BOOL angle_get_bool_no(id self, SEL _cmd) {
	(void)self;
	(void)_cmd;
	return NO;
}

static void angle_set_mtl_size_noop(id self, SEL _cmd, AngleMTLSize sz) {
	(void)self;
	(void)_cmd;
	(void)sz;
}

static AngleMTLSize angle_get_mtl_size_zero(id self, SEL _cmd) {
	(void)self;
	(void)_cmd;
	AngleMTLSize zero = { 0, 0, 0 };
	return zero;
}

static void install_missing_method(Class cls, const char *sel_name, IMP imp, const char *encoding) {
	SEL sel = sel_registerName(sel_name);
	if (class_getInstanceMethod(cls, sel) == NULL)
		(void)class_addMethod(cls, sel, imp, encoding);
}

static bool swizzle_method_locked(
	Class cls,
	SEL orig_sel,
	SEL saved_sel,
	IMP replacement_imp,
	const char *fallback_encoding
) {
	if (class_getInstanceMethod(cls, saved_sel) != NULL)
		return true;

	Method m = class_getInstanceMethod(cls, orig_sel);
	if (m == NULL)
		return false;

	IMP orig_imp = method_getImplementation(m);
	if (orig_imp == NULL)
		return false;

	const char *encoding = method_getTypeEncoding(m);
	if (encoding == NULL)
		encoding = fallback_encoding;

	if (!class_addMethod(cls, saved_sel, orig_imp, encoding))
		return false;

	if (!class_addMethod(cls, orig_sel, replacement_imp, encoding))
		(void)method_setImplementation(m, replacement_imp);

	return true;
}

static bool swizzle_device_class_locked(const char *device_class_name) {
	if (device_class_name == NULL || device_class_name[0] == '\0')
		return false;

	Class cls = objc_getClass(device_class_name);
	if (cls == Nil)
		return false;

	if (!swizzle_method_locked(
		cls,
		sel_registerName("supportsFamily:"),
		g_orig_supports_family_sel,
		(IMP)angle_supports_family,
		"c@:q"
	)) {
		return false;
	}

	// Swizzle shader library creation when present on the target device class.
	(void)swizzle_method_locked(
		cls,
		sel_registerName("newLibraryWithSource:options:error:"),
		g_orig_new_lib_sync_sel,
		(IMP)angle_new_library_with_source_sync,
		"@@:@@^@"
	);
	(void)swizzle_method_locked(
		cls,
		sel_registerName("newLibraryWithSource:options:completionHandler:"),
		g_orig_new_lib_async_sel,
		(IMP)angle_new_library_with_source_async,
		"v@:@@@"
	);

	return true;
}

static void install_compile_options_shims_locked(const char *compile_options_class_name) {
	if (compile_options_class_name == NULL || compile_options_class_name[0] == '\0')
		return;

	Class co_cls = objc_getClass(compile_options_class_name);
	if (co_cls == Nil)
		return;

	// Only add macOS 13-15 MTLCompileOptions properties when absent (e.g. legacy
	// Monterey 12.5 or Ventura 13.2.1 MetalOld.dylib running on Sequoia+); native
	// macOS 15+ Metal.framework and Tahoe Metal shims remain untouched.
	install_missing_method(co_cls, "setMathMode:", (IMP)angle_set_math_mode, "v@:q");
	install_missing_method(co_cls, "mathMode", (IMP)angle_get_math_mode, "q@:");
	install_missing_method(co_cls, "setMathFloatingPointFunctions:", (IMP)angle_set_long_noop, "v@:q");
	install_missing_method(co_cls, "mathFloatingPointFunctions", (IMP)angle_get_long_zero, "q@:");
	install_missing_method(co_cls, "setOptimizationLevel:", (IMP)angle_set_long_noop, "v@:q");
	install_missing_method(co_cls, "optimizationLevel", (IMP)angle_get_long_zero, "q@:");
	install_missing_method(co_cls, "setMaxTotalThreadsPerThreadgroup:", (IMP)angle_set_ulong_noop, "v@:Q");
	install_missing_method(co_cls, "maxTotalThreadsPerThreadgroup", (IMP)angle_get_ulong_zero, "Q@:");
	install_missing_method(co_cls, "setEnableLogging:", (IMP)angle_set_bool_noop, "v@:c");
	install_missing_method(co_cls, "enableLogging", (IMP)angle_get_bool_no, "c@:");
	install_missing_method(co_cls, "setAllowReferencingUndefinedSymbols:", (IMP)angle_set_bool_noop, "v@:c");
	install_missing_method(co_cls, "allowReferencingUndefinedSymbols", (IMP)angle_get_bool_no, "c@:");
	install_missing_method(co_cls, "setCompileSymbolVisibility:", (IMP)angle_set_long_noop, "v@:q");
	install_missing_method(co_cls, "compileSymbolVisibility", (IMP)angle_get_long_zero, "q@:");
	install_missing_method(co_cls, "setRequiredThreadsPerThreadgroup:", (IMP)angle_set_mtl_size_noop, "v@:{?=QQQ}");
	install_missing_method(co_cls, "requiredThreadsPerThreadgroup", (IMP)angle_get_mtl_size_zero, "{?=QQQ}@:");
}

static void apply_angle_env_defaults_locked(void) {
	(void)setenv("ANGLE_FEATURE_OVERRIDES_DISABLED", kAngleDisabledFeaturesDefault, 0);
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
