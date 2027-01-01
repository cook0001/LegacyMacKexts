// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Daniel Cook (cook0001). All Rights Reserved.
//
// Workaround patterns for legacy Intel Mac1 (libIGIL-Metal) unpack_snorm4x8_to_float
// vertex-shader miscompilation and Metal 3802 [[max_total_threads_per_threadgroup(N)]]
// compiler failures were identified by Sergio Vagni (@Giovagni, chrome-oclp-gpu-fix, MIT)
// and re-implemented here in standalone C11 without Foundation or as_type<char4>/signed-shift UB.

#include "angle_shader.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static const char kSnormHelperSentinel[] = "_amf_unpack_snorm4x8_to_float";
static const char kUnormHelperSentinel[] = "_amf_unpack_unorm4x8_to_float";

static const char kSnormHelper[] =
	"inline metal::float4 _amf_unpack_snorm4x8_to_float(uint x) {\n"
	"  metal::uint4 u = metal::uint4(x & 0xffu, (x >> 8u) & 0xffu, (x >> 16u) & 0xffu, x >> 24u);\n"
	"  metal::int4 b = metal::int4(u) - metal::int4((u & 0x80u) << 1u);\n"
	"  return metal::max(metal::float4(b) / 127.0f, -1.0f);\n"
	"}\n";

static const char kUnormHelper[] =
	"inline metal::float4 _amf_unpack_unorm4x8_to_float(uint x) {\n"
	"  metal::uint4 u = metal::uint4(x & 0xffu, (x >> 8u) & 0xffu, (x >> 16u) & 0xffu, x >> 24u);\n"
	"  return metal::float4(u) / 255.0f;\n"
	"}\n";

static const char kIncludeMetalStdlib[] = "#include <metal_stdlib>\n";

typedef struct StrBuf {
	char *data;
	size_t len;
	size_t cap;
	bool oom;
} StrBuf;

static bool sb_reserve(StrBuf *sb, size_t extra) {
	if (sb->oom)
		return false;
	if (extra > SIZE_MAX - sb->len - 1) {
		sb->oom = true;
		return false;
	}
	const size_t needed = sb->len + extra + 1;
	if (needed <= sb->cap)
		return true;
	size_t new_cap = sb->cap ? sb->cap : 256;
	while (new_cap < needed) {
		if (new_cap > SIZE_MAX / 2) {
			new_cap = needed;
			break;
		}
		new_cap *= 2;
	}
	char *next = (char *)realloc(sb->data, new_cap);
	if (next == NULL) {
		sb->oom = true;
		return false;
	}
	sb->data = next;
	sb->cap = new_cap;
	return true;
}

static bool sb_append_mem(StrBuf *sb, const char *mem, size_t n) {
	if (n == 0)
		return !sb->oom;
	if (!sb_reserve(sb, n))
		return false;
	memcpy(sb->data + sb->len, mem, n);
	sb->len += n;
	sb->data[sb->len] = '\0';
	return true;
}

static bool sb_append_cstr(StrBuf *sb, const char *s) {
	return sb_append_mem(sb, s, strlen(s));
}

static bool sb_append_char(StrBuf *sb, char c) {
	return sb_append_mem(sb, &c, 1);
}

static bool is_ident_char(char c) {
	return (c >= 'a' && c <= 'z') ||
	       (c >= 'A' && c <= 'Z') ||
	       (c >= '0' && c <= '9') ||
	       c == '_';
}

static bool is_space_or_tab(char c) {
	return c == ' ' || c == '\t';
}

static bool is_ws(char c) {
	return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

static size_t skip_line_comment(const char *s, size_t len, size_t i) {
	i += 2;
	while (i < len && s[i] != '\n')
		++i;
	if (i < len && s[i] == '\n')
		++i;
	return i;
}

static size_t skip_block_comment(const char *s, size_t len, size_t i) {
	i += 2;
	while (i + 1 < len && !(s[i] == '*' && s[i + 1] == '/'))
		++i;
	return (i + 1 < len) ? i + 2 : len;
}

static size_t skip_quoted(const char *s, size_t len, size_t i, char quote) {
	++i;
	while (i < len) {
		if (s[i] == '\\' && i + 1 < len) {
			i += 2;
			continue;
		}
		if (s[i] == quote)
			return i + 1;
		++i;
	}
	return len;
}

// Checks whether line starting at line_start (after optional leading whitespace)
// is a `#include <metal_stdlib>` directive. If so, returns true and sets *out_after_line
// to the byte index immediately following the line's newline (or len at EOF).
static bool match_include_metal_stdlib(
	const char *s,
	size_t len,
	size_t line_start,
	size_t *out_after_line
) {
	size_t p = line_start;
	while (p < len && is_space_or_tab(s[p]))
		++p;
	if (p >= len || s[p] != '#')
		return false;
	++p;
	while (p < len && is_space_or_tab(s[p]))
		++p;
	if (p + 7 > len || memcmp(s + p, "include", 7) != 0)
		return false;
	p += 7;
	if (p >= len || (!is_space_or_tab(s[p]) && s[p] != '<'))
		return false;
	while (p < len && is_space_or_tab(s[p]))
		++p;
	static const char kHeader[] = "<metal_stdlib>";
	const size_t hlen = sizeof(kHeader) - 1;
	if (p + hlen > len || memcmp(s + p, kHeader, hlen) != 0)
		return false;
	p += hlen;
	while (p < len && s[p] != '\n')
		++p;
	if (p < len && s[p] == '\n')
		++p;
	*out_after_line = p;
	return true;
}

// Checks whether the trimmed attribute item [start, end) is
// `max_total_threads_per_threadgroup(<args>)` (with balanced parens).
static bool is_max_threads_attr_item(const char *s, size_t start, size_t end) {
	static const char kAttr[] = "max_total_threads_per_threadgroup";
	const size_t alen = sizeof(kAttr) - 1;

	while (start < end && is_ws(s[start]))
		++start;
	while (end > start && is_ws(s[end - 1]))
		--end;
	if (end - start <= alen || memcmp(s + start, kAttr, alen) != 0)
		return false;
	size_t p = start + alen;
	while (p < end && is_ws(s[p]))
		++p;
	if (p >= end || s[p] != '(')
		return false;
	int depth = 0;
	while (p < end) {
		if (s[p] == '(')
			++depth;
		else if (s[p] == ')') {
			--depth;
			if (depth == 0) {
				++p;
				break;
			}
		}
		++p;
	}
	if (depth != 0)
		return false;
	while (p < end && is_ws(s[p]))
		++p;
	return p == end;
}

// Attempts to process a `[[ ... ]]` attribute block starting at idx.
// If it removes at least one max_total_threads_per_threadgroup(...) item, emits the
// rewritten block (or nothing if empty) into sb, sets *out_next_idx past `]]`, and returns true.
static bool try_strip_max_threads_block(
	const char *s,
	size_t len,
	size_t idx,
	StrBuf *sb,
	size_t *out_next_idx
) {
	size_t p = idx + 2;
	int paren_depth = 0;
	size_t close_idx = SIZE_MAX;

	while (p + 1 < len) {
		if (s[p] == '/' && s[p + 1] == '/') {
			p = skip_line_comment(s, len, p);
			continue;
		}
		if (s[p] == '/' && s[p + 1] == '*') {
			p = skip_block_comment(s, len, p);
			continue;
		}
		if (s[p] == '"' || s[p] == '\'') {
			p = skip_quoted(s, len, p, s[p]);
			continue;
		}
		if (s[p] == '(') {
			++paren_depth;
			++p;
			continue;
		}
		if (s[p] == ')') {
			if (paren_depth > 0)
				--paren_depth;
			++p;
			continue;
		}
		if (paren_depth == 0 && s[p] == ']' && s[p + 1] == ']') {
			close_idx = p;
			break;
		}
		++p;
	}
	if (close_idx == SIZE_MAX)
		return false;

	// Quick check before splitting items.
	bool has_target = false;
	{
		size_t cur = idx + 2;
		int depth = 0;
		size_t item_start = cur;
		while (cur <= close_idx) {
			if (cur < close_idx) {
				if (cur + 1 < close_idx && s[cur] == '/' && s[cur + 1] == '/') {
					cur = skip_line_comment(s, close_idx, cur);
					continue;
				}
				if (cur + 1 < close_idx && s[cur] == '/' && s[cur + 1] == '*') {
					cur = skip_block_comment(s, close_idx, cur);
					continue;
				}
				if (s[cur] == '"' || s[cur] == '\'') {
					cur = skip_quoted(s, close_idx, cur, s[cur]);
					continue;
				}
			}
			bool at_sep = false;
			if (cur == close_idx) {
				at_sep = true;
			} else if (s[cur] == '(') {
				++depth;
			} else if (s[cur] == ')' && depth > 0) {
				--depth;
			} else if (depth == 0 && s[cur] == ',') {
				at_sep = true;
			}
			if (at_sep) {
				if (is_max_threads_attr_item(s, item_start, cur)) {
					has_target = true;
					break;
				}
				item_start = cur + 1;
			}
			++cur;
		}
	}
	if (!has_target)
		return false;

	// Emit remaining non-target items cleanly.
	size_t cur = idx + 2;
	int depth = 0;
	size_t item_start = cur;
	size_t kept = 0;
	while (cur <= close_idx) {
		if (cur < close_idx) {
			if (cur + 1 < close_idx && s[cur] == '/' && s[cur + 1] == '/') {
				cur = skip_line_comment(s, close_idx, cur);
				continue;
			}
			if (cur + 1 < close_idx && s[cur] == '/' && s[cur + 1] == '*') {
				cur = skip_block_comment(s, close_idx, cur);
				continue;
			}
			if (s[cur] == '"' || s[cur] == '\'') {
				cur = skip_quoted(s, close_idx, cur, s[cur]);
				continue;
			}
		}
		bool at_sep = false;
		if (cur == close_idx) {
			at_sep = true;
		} else if (s[cur] == '(') {
			++depth;
		} else if (s[cur] == ')' && depth > 0) {
			--depth;
		} else if (depth == 0 && s[cur] == ',') {
			at_sep = true;
		}
		if (at_sep) {
			size_t ts = item_start;
			size_t te = cur;
			while (ts < te && is_ws(s[ts]))
				++ts;
			while (te > ts && is_ws(s[te - 1]))
				--te;
			if (te > ts && !is_max_threads_attr_item(s, ts, te)) {
				if (kept == 0)
					(void)sb_append_mem(sb, "[[", 2);
				else
					(void)sb_append_mem(sb, ", ", 2);
				(void)sb_append_mem(sb, s + ts, te - ts);
				++kept;
			}
			item_start = cur + 1;
		}
		++cur;
	}
	if (kept > 0) {
		(void)sb_append_mem(sb, "]]", 2);
	} else if (idx > 0 && close_idx + 2 < len &&
	           is_ident_char(s[idx - 1]) && is_ident_char(s[close_idx + 2])) {
		// Prevent adjacent identifier tokens from pasting together when removing [[...]].
		(void)sb_append_char(sb, ' ');
	}

	*out_next_idx = close_idx + 2;
	return true;
}

typedef struct UnpackMatch {
	size_t consumed;
	const char *replacement;
	bool is_snorm;
} UnpackMatch;

static bool try_match_unpack_call(
	const char *s,
	size_t len,
	size_t idx,
	UnpackMatch *out_match
) {
	// Ensure we are not in the middle of an identifier.
	if (idx > 0 && is_ident_char(s[idx - 1]))
		return false;

	bool qualified = false;
	size_t p = idx;
	if (p + 7 <= len && memcmp(s + p, "metal::", 7) == 0) {
		// Reject `foo::metal::...` or `x.metal::...`
		if (idx > 0 && (s[idx - 1] == ':' || s[idx - 1] == '.' || s[idx - 1] == '>'))
			return false;
		qualified = true;
		p += 7;
	} else {
		// Unqualified call must not follow `.`, `->`, or `::`.
		if (idx > 0 && (s[idx - 1] == '.' || s[idx - 1] == ':' || s[idx - 1] == '>'))
			return false;
	}

	static const char kSnorm[] = "unpack_snorm4x8_to_float";
	static const char kUnorm[] = "unpack_unorm4x8_to_float";
	const size_t nlen = sizeof(kSnorm) - 1; // Both names have identical length (24).

	const char *repl = NULL;
	bool is_snorm = false;
	if (p + nlen <= len && memcmp(s + p, kSnorm, nlen) == 0) {
		repl = "_amf_unpack_snorm4x8_to_float";
		is_snorm = true;
	} else if (p + nlen <= len && memcmp(s + p, kUnorm, nlen) == 0) {
		repl = "_amf_unpack_unorm4x8_to_float";
	} else {
		(void)qualified;
		return false;
	}

	const size_t after_name = p + nlen;
	if (after_name < len && is_ident_char(s[after_name]))
		return false;

	size_t q = after_name;
	while (q < len && is_ws(s[q]))
		++q;
	if (q >= len || s[q] != '(')
		return false;

	out_match->consumed = after_name - idx;
	out_match->replacement = repl;
	out_match->is_snorm = is_snorm;
	return true;
}

char *angle_rewrite_metal_shader_source(
	const char *source,
	unsigned int flags,
	size_t *out_len,
	unsigned int *out_applied_flags
) {
	if (out_len != NULL)
		*out_len = 0;
	if (out_applied_flags != NULL)
		*out_applied_flags = ANGLE_SHADER_REWRITE_NONE;
	if (source == NULL || flags == ANGLE_SHADER_REWRITE_NONE)
		return NULL;

	const bool want_unpack =
		(flags & ANGLE_SHADER_REWRITE_UNPACK_4X8) != 0 &&
		(strstr(source, "unpack_snorm4x8_to_float") != NULL ||
		 strstr(source, "unpack_unorm4x8_to_float") != NULL);
	const bool want_strip =
		(flags & ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS) != 0 &&
		strstr(source, "max_total_threads_per_threadgroup") != NULL;

	if (!want_unpack && !want_strip)
		return NULL;

	const size_t len = strlen(source);
	const bool already_has_snorm = strstr(source, kSnormHelperSentinel) != NULL;
	const bool already_has_unorm = strstr(source, kUnormHelperSentinel) != NULL;

	StrBuf out = { NULL, 0, 0, false };
	if (!sb_reserve(&out, len + sizeof(kSnormHelper) + sizeof(kUnormHelper) + sizeof(kIncludeMetalStdlib) + 64))
		return NULL;

	unsigned int applied = ANGLE_SHADER_REWRITE_NONE;
	bool used_snorm = false;
	bool used_unorm = false;
	bool found_include = false;
	size_t include_out_pos = 0;
	bool at_line_start = true;

	size_t i = 0;
	while (i < len && !out.oom) {
		if (at_line_start && !found_include) {
			size_t after_inc = 0;
			if (match_include_metal_stdlib(source, len, i, &after_inc)) {
				(void)sb_append_mem(&out, source + i, after_inc - i);
				include_out_pos = out.len;
				found_include = true;
				i = after_inc;
				at_line_start = true;
				continue;
			}
		}

		if (i + 1 < len && source[i] == '/' && source[i + 1] == '/') {
			size_t next = skip_line_comment(source, len, i);
			(void)sb_append_mem(&out, source + i, next - i);
			at_line_start = (next > i && source[next - 1] == '\n');
			i = next;
			continue;
		}
		if (i + 1 < len && source[i] == '/' && source[i + 1] == '*') {
			size_t next = skip_block_comment(source, len, i);
			(void)sb_append_mem(&out, source + i, next - i);
			at_line_start = (next > i && source[next - 1] == '\n');
			i = next;
			continue;
		}
		if (source[i] == '"' || source[i] == '\'') {
			size_t next = skip_quoted(source, len, i, source[i]);
			(void)sb_append_mem(&out, source + i, next - i);
			at_line_start = false;
			i = next;
			continue;
		}

		if (want_strip && i + 1 < len && source[i] == '[' && source[i + 1] == '[') {
			size_t next = 0;
			if (try_strip_max_threads_block(source, len, i, &out, &next)) {
				applied |= ANGLE_SHADER_REWRITE_STRIP_MAX_THREADS;
				at_line_start = false;
				i = next;
				continue;
			}
		}

		if (want_unpack && (source[i] == 'm' || source[i] == 'u')) {
			UnpackMatch m;
			if (try_match_unpack_call(source, len, i, &m)) {
				(void)sb_append_cstr(&out, m.replacement);
				applied |= ANGLE_SHADER_REWRITE_UNPACK_4X8;
				if (m.is_snorm)
					used_snorm = true;
				else
					used_unorm = true;
				at_line_start = false;
				i += m.consumed;
				continue;
			}
		}

		const char c = source[i++];
		(void)sb_append_char(&out, c);
		if (c == '\n')
			at_line_start = true;
		else if (!is_space_or_tab(c) && c != '\r')
			at_line_start = false;
	}

	if (out.oom || applied == ANGLE_SHADER_REWRITE_NONE) {
		free(out.data);
		return NULL;
	}

	const bool emit_snorm = used_snorm && !already_has_snorm;
	const bool emit_unorm = used_unorm && !already_has_unorm;
	if (emit_snorm || emit_unorm) {
		const size_t snorm_len = emit_snorm ? (sizeof(kSnormHelper) - 1) : 0;
		const size_t unorm_len = emit_unorm ? (sizeof(kUnormHelper) - 1) : 0;
		const size_t inc_len = found_include ? 0 : (sizeof(kIncludeMetalStdlib) - 1);
		const size_t need_newline = (found_include && include_out_pos > 0 && out.data[include_out_pos - 1] != '\n') ? 1 : 0;
		const size_t splice_len = inc_len + need_newline + snorm_len + unorm_len;
		const size_t splice_pos = found_include ? include_out_pos : 0;

		if (!sb_reserve(&out, splice_len)) {
			free(out.data);
			return NULL;
		}
		memmove(out.data + splice_pos + splice_len, out.data + splice_pos, out.len - splice_pos + 1);
		size_t cur = splice_pos;
		if (inc_len > 0) {
			memcpy(out.data + cur, kIncludeMetalStdlib, inc_len);
			cur += inc_len;
		}
		if (need_newline > 0) {
			out.data[cur++] = '\n';
		}
		if (snorm_len > 0) {
			memcpy(out.data + cur, kSnormHelper, snorm_len);
			cur += snorm_len;
		}
		if (unorm_len > 0) {
			memcpy(out.data + cur, kUnormHelper, unorm_len);
		}
		out.len += splice_len;
	}

	if (out_len != NULL)
		*out_len = out.len;
	if (out_applied_flags != NULL)
		*out_applied_flags = applied;
	return out.data;
}
