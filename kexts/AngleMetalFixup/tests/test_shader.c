// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.

#include "angle_shader.h"

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_fast_path_returns_null(void) {
	size_t len = 99;
	unsigned int applied = 99;
	assert(angle_rewrite_metal_shader_source(NULL, ANGLE_SHADER_REWRITE_UNPACK_4X8, &len, &applied) == NULL);
	assert(len == 0 && applied == 0);

	const char *plain =
		"#include <metal_stdlib>\n"
		"using namespace metal;\n"
		"vertex float4 vmain() { return float4(0.0f); }\n";
	assert(angle_rewrite_metal_shader_source(plain, ANGLE_SHADER_REWRITE_NONE, &len, &applied) == NULL);
	assert(angle_rewrite_metal_shader_source(
		plain,
		ANGLE_SHADER_REWRITE_UNPACK_4X8 | ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS,
		&len,
		&applied
	) == NULL);
	assert(len == 0 && applied == 0);
}

static void test_angle_vertex_shader_unpack_rewrite(void) {
	const char *src =
		"#include <metal_stdlib>\n"
		"struct ANGLEUniforms { uint ANGLE_flipXY; uint color; };\n"
		"vertex metal::float4 main0(constant ANGLEUniforms &u [[buffer(0)]]) {\n"
		"  metal::float4 p = metal::float4(1.0f);\n"
		"  p.y *= metal::unpack_snorm4x8_to_float(u.ANGLE_flipXY).w;\n"
		"  p *= metal::unpack_unorm4x8_to_float(u.color);\n"
		"  return p;\n"
		"}\n";

	size_t out_len = 0;
	unsigned int applied = 0;
	char *rewritten = angle_rewrite_metal_shader_source(
		src,
		ANGLE_SHADER_REWRITE_UNPACK_4X8 | ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS,
		&out_len,
		&applied
	);
	assert(rewritten != NULL);
	assert(out_len == strlen(rewritten));
	assert(applied == ANGLE_SHADER_REWRITE_UNPACK_4X8);
	assert(strstr(rewritten, "metal::unpack_snorm4x8_to_float") == NULL);
	assert(strstr(rewritten, "metal::unpack_unorm4x8_to_float") == NULL);
	assert(strstr(rewritten, "inline metal::float4 _amf_unpack_snorm4x8_to_float(uint x)") != NULL);
	assert(strstr(rewritten, "inline metal::float4 _amf_unpack_unorm4x8_to_float(uint x)") != NULL);
	assert(strstr(rewritten, "static inline") == NULL);
	assert(strstr(rewritten, "p.y *= _amf_unpack_snorm4x8_to_float(u.ANGLE_flipXY).w;") != NULL);
	assert(strstr(rewritten, "p *= _amf_unpack_unorm4x8_to_float(u.color);") != NULL);

	// Helper must be placed after #include <metal_stdlib> and before vertex function.
	const char *p_inc = strstr(rewritten, "#include <metal_stdlib>");
	const char *p_helper = strstr(rewritten, "inline metal::float4 _amf_unpack_snorm4x8_to_float");
	const char *p_vert = strstr(rewritten, "vertex metal::float4 main0");
	assert(p_inc != NULL && p_helper != NULL && p_vert != NULL);
	assert(p_inc < p_helper && p_helper < p_vert);

	// Idempotent: re-running on already-rewritten shader must return NULL.
	assert(angle_rewrite_metal_shader_source(
		rewritten,
		ANGLE_SHADER_REWRITE_UNPACK_4X8 | ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS,
		&out_len,
		&applied
	) == NULL);

	free(rewritten);

	// Snorm-only shaders must emit only _amf_unpack_snorm4x8_to_float.
	const char *snorm_only =
		"#include <metal_stdlib>\n"
		"vertex metal::float4 v(constant uint &u [[buffer(0)]]) { return metal::unpack_snorm4x8_to_float(u); }\n";
	char *r_snorm = angle_rewrite_metal_shader_source(snorm_only, ANGLE_SHADER_REWRITE_UNPACK_4X8, &out_len, &applied);
	assert(r_snorm != NULL);
	assert(strstr(r_snorm, "inline metal::float4 _amf_unpack_snorm4x8_to_float(uint x)") != NULL);
	assert(strstr(r_snorm, "_amf_unpack_unorm4x8_to_float") == NULL);
	free(r_snorm);

	// Unorm-only shaders must emit only _amf_unpack_unorm4x8_to_float.
	const char *unorm_only =
		"#include <metal_stdlib>\n"
		"vertex metal::float4 v(constant uint &u [[buffer(0)]]) { return metal::unpack_unorm4x8_to_float(u); }\n";
	char *r_unorm = angle_rewrite_metal_shader_source(unorm_only, ANGLE_SHADER_REWRITE_UNPACK_4X8, &out_len, &applied);
	assert(r_unorm != NULL);
	assert(strstr(r_unorm, "inline metal::float4 _amf_unpack_unorm4x8_to_float(uint x)") != NULL);
	assert(strstr(r_unorm, "_amf_unpack_snorm4x8_to_float") == NULL);
	free(r_unorm);
}

static void test_unqualified_and_missing_include(void) {
	const char *src =
		"using namespace metal;\n"
		"float4 f(uint v) { return unpack_snorm4x8_to_float (v) + unpack_unorm4x8_to_float(v); }\n";
	size_t out_len = 0;
	unsigned int applied = 0;
	char *rewritten = angle_rewrite_metal_shader_source(src, ANGLE_SHADER_REWRITE_UNPACK_4X8, &out_len, &applied);
	assert(rewritten != NULL);
	assert(applied == ANGLE_SHADER_REWRITE_UNPACK_4X8);
	assert(strncmp(rewritten, "#include <metal_stdlib>\n", 24) == 0);
	assert(strstr(rewritten, "_amf_unpack_snorm4x8_to_float (v)") != NULL);
	assert(strstr(rewritten, "_amf_unpack_unorm4x8_to_float(v)") != NULL);
	free(rewritten);
}

static void test_comments_strings_and_identifier_boundaries_untouched(void) {
	const char *src =
		"#include <metal_stdlib>\n"
		"// metal::unpack_snorm4x8_to_float(x) [[max_total_threads_per_threadgroup(64)]]\n"
		"/* unpack_unorm4x8_to_float(y) [[max_total_threads_per_threadgroup(128)]] */\n"
		"constant char msg[] = \"metal::unpack_snorm4x8_to_float(z) [[max_total_threads_per_threadgroup(32)]]\";\n"
		"float4 my_unpack_snorm4x8_to_float(uint x);\n"
		"float4 g(uint x) { return my_unpack_snorm4x8_to_float(x) + obj.unpack_snorm4x8_to_float(x) + foo::unpack_unorm4x8_to_float(x); }\n";
	size_t out_len = 0;
	unsigned int applied = 0;
	char *rewritten = angle_rewrite_metal_shader_source(
		src,
		ANGLE_SHADER_REWRITE_UNPACK_4X8 | ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS,
		&out_len,
		&applied
	);
	assert(rewritten == NULL);
	assert(applied == ANGLE_SHADER_REWRITE_NONE);
}

static void test_strip_max_total_threads_attribute(void) {
	const char *standalone =
		"#include <metal_stdlib>\n"
		"[[max_total_threads_per_threadgroup(64)]]\n"
		"kernel void cmain() {}\n";
	size_t out_len = 0;
	unsigned int applied = 0;
	char *r1 = angle_rewrite_metal_shader_source(standalone, ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS, &out_len, &applied);
	assert(r1 != NULL);
	assert(applied == ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS);
	assert(strstr(r1, "max_total_threads_per_threadgroup") == NULL);
	assert(strstr(r1, "[[") == NULL);
	assert(strstr(r1, "kernel void cmain() {}") != NULL);
	free(r1);

	const char *multi_attr =
		"#include <metal_stdlib>\n"
		"[[ visible, max_total_threads_per_threadgroup( 16 * 16 ), function_constant(0) ]]\n"
		"kernel void cmain2() {}\n";
	char *r2 = angle_rewrite_metal_shader_source(multi_attr, ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS, &out_len, &applied);
	assert(r2 != NULL);
	assert(applied == ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS);
	assert(strstr(r2, "max_total_threads_per_threadgroup") == NULL);
	assert(strstr(r2, "[[visible, function_constant(0)]]") != NULL);
	free(r2);

	// Combined unpack + max_total_threads_per_threadgroup rewrite.
	const char *combined =
		"#include <metal_stdlib>\r\n"
		"[[ max_total_threads_per_threadgroup(256) ]]\r\n"
		"kernel void k(constant uint &u [[buffer(0)]]) { auto v = metal::unpack_snorm4x8_to_float(u); (void)v; }\r\n";
	char *r3 = angle_rewrite_metal_shader_source(
		combined,
		ANGLE_SHADER_REWRITE_UNPACK_4X8 | ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS,
		&out_len,
		&applied
	);
	assert(r3 != NULL);
	assert(applied == (ANGLE_SHADER_REWRITE_UNPACK_4X8 | ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS));
	assert(strstr(r3, "max_total_threads_per_threadgroup") == NULL);
	assert(strstr(r3, "[[buffer(0)]]") != NULL);
	assert(strstr(r3, "_amf_unpack_snorm4x8_to_float(u)") != NULL);
	free(r3);

	// When only STRIP_MAX_THREADS is set (e.g. Kepler), unpack_snorm4x8_to_float must remain untouched.
	char *r4 = angle_rewrite_metal_shader_source(
		combined,
		ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS,
		&out_len,
		&applied
	);
	assert(r4 != NULL);
	assert(applied == ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS);
	assert(strstr(r4, "max_total_threads_per_threadgroup") == NULL);
	assert(strstr(r4, "metal::unpack_snorm4x8_to_float(u)") != NULL);
	assert(strstr(r4, "_amf_unpack_snorm4x8_to_float") == NULL);
	free(r4);

	// Adjacent identifiers around stripped [[...]] must remain separated by a space.
	const char *tight =
		"#include <metal_stdlib>\n"
		"kernel[[max_total_threads_per_threadgroup(64)]]void cmain3() {}\n";
	char *r5 = angle_rewrite_metal_shader_source(tight, ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS, &out_len, &applied);
	assert(r5 != NULL);
	assert(strstr(r5, "kernel void cmain3() {}") != NULL);
	free(r5);

	// Sibling attributes containing quoted commas must remain intact.
	const char *quoted_comma =
		"#include <metal_stdlib>\n"
		"[[max_total_threads_per_threadgroup(64), user(\"a,b\")]]\n"
		"kernel void cmain4() {}\n";
	char *r6 = angle_rewrite_metal_shader_source(quoted_comma, ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS, &out_len, &applied);
	assert(r6 != NULL);
	assert(strstr(r6, "[[user(\"a,b\")]]") != NULL);
	assert(strstr(r6, "max_total_threads_per_threadgroup") == NULL);
	free(r6);
}

static void test_bitwise_unpack_math_exactness(void) {
	// Verify the exact arithmetic used inside _amf_unpack_{snorm,unorm}4x8_to_float
	// across all 256 byte values in every lane.
	for (uint32_t lane = 0; lane < 4; ++lane) {
		for (uint32_t byte = 0; byte < 256; ++byte) {
			uint32_t x = byte << (lane * 8u);
			uint32_t u = (x >> (lane * 8u)) & 0xffu;
			int32_t b = (int32_t)u - (int32_t)((u & 0x80u) << 1u);
			int8_t expected_signed = (int8_t)byte;
			assert(b == (int32_t)expected_signed);

			float snorm = (float)b / 127.0f;
			if (snorm < -1.0f)
				snorm = -1.0f;
			float expected_snorm = fmaxf((float)expected_signed / 127.0f, -1.0f);
			assert(snorm == expected_snorm);

			float unorm = (float)u / 255.0f;
			float expected_unorm = (float)byte / 255.0f;
			assert(unorm == expected_unorm);
		}
	}
}

int main(void) {
	test_fast_path_returns_null();
	test_angle_vertex_shader_unpack_rewrite();
	test_unqualified_and_missing_include();
	test_comments_strings_and_identifier_boundaries_untouched();
	test_strip_max_total_threads_attribute();
	test_bitwise_unpack_math_exactness();
	puts("test_shader passed.");
	return 0;
}
