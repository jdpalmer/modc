/* utf8 package smoke tests. */
#include <assert.h>

#include <utf8>

#include <stddef.h>
#include <stdint.h>
#include <string.h>

int test_ascii_roundtrip() {
	char buf[4] = { 0 };
	const char[..] s = "A";
	auto (r, sz) = s.decode_rune(0);
	if (r != 'A' || sz != 1) {
		return 1;
	}
	if (utf8_encode_rune((uint32_t)'A', ranged(buf, 4)) != 1 || buf[0] != 'A') {
		return 2;
	}
	return 0;
}

int test_multibyte() {
	/* U+00E9 é → C3 A9; U+1F4A9 💩 → F0 9F 92 A9 */
	const char[..] e = "\xC3\xA9";
	const char[..] poop = "\xF0\x9F\x92\xA9";
	char buf[4] = { 0 };
	{
		auto (r, sz) = e.decode_rune(0);
		if (r != 0xE9 || sz != 2) {
			return 1;
		}
		if (utf8_encode_rune(0xE9, ranged(buf, 4)) != 2) {
			return 2;
		}
		if (buf[0] != 0xC3 || buf[1] != 0xA9) {
			return 3;
		}
	}
	{
		auto (r, sz) = poop.decode_strict(0);
		if (r != 0x1F4A9 || sz != 4) {
			return 4;
		}
	}
	return 0;
}

int test_nav() {
	const char[..] s = "a\xC3\xA9b";
	if (s.next_offset(0) != 1) {
		return 1;
	}
	if (s.next_offset(1) != 3) {
		return 2;
	}
	if (s.prev_offset(3) != 1) {
		return 3;
	}
	if (s.prev_offset(1) != 0) {
		return 4;
	}
	return 0;
}

int test_strict_reject() {
	/* overlong 2-byte encoding of '/' */
	const char[..] overlong = "\xC0\xAF";
	/* truncated */
	const char[..] trunc = "\xE2\x82";
	auto (r0, z0) = overlong.decode_strict(0);
	auto (r1, z1) = trunc.decode_strict(0);
	(void)r0;
	(void)r1;
	if (z0 != 0 || z1 != 0) {
		return 1;
	}
	if (overlong.is_utf8() || trunc.is_utf8()) {
		return 2;
	}
	{
		const char[..] ok = "ok";
		const char[..] empty = "";
		if (!ok.is_utf8() || !empty.is_utf8()) {
			return 3;
		}
	}
	return 0;
}

int test_width() {
	const char[..] s = "ab\xC3\xA9";
	if (utf8_rune_width((uint32_t)'A') != 1) {
		return 1;
	}
	/* U+4E00 一 — CJK ideograph → 2 columns in the heuristic */
	if (utf8_rune_width(0x4E00) != 2) {
		return 2;
	}
	if (utf8_rune_width((uint32_t)'\n') != 0) {
		return 3;
	}
	if (s.prefix_cols(4) != 3) {
		return 4;
	}
	return 0;
}

int test_encode_surrogate() {
	char buf[4] = { 0 };
	/* U+D800 lone surrogate → U+FFFD (ef bf bd) */
	if (utf8_encode_rune(0xD800, ranged(buf, 4)) != 3) {
		return 1;
	}
	if (buf[0] != 0xEF || buf[1] != 0xBF || buf[2] != 0xBD) {
		return 2;
	}
	/* out-of-range → same replacement */
	if (utf8_encode_rune(0x110000, ranged(buf, 4)) != 3) {
		return 3;
	}
	if (buf[0] != 0xEF || buf[1] != 0xBF || buf[2] != 0xBD) {
		return 4;
	}
	return 0;
}

int test_tolerant_trunc() {
	const char[..] trunc = "\xE2\x82";
	/* incomplete U+20AC */
	auto (r, sz) = trunc.decode_rune(0);
	/* Tolerant: first byte as a 1-byte “rune”, not a failure. */
	if (sz != 1 || r != 0xE2) {
		return 1;
	}
	{
		auto (r2, z2) = trunc.decode_strict(0);
		(void)r2;
		if (z2 != 0) {
			return 2;
		}
	}
	/* Empty / OOB → (0, 0), not U+FFFD. */
	{
		const char[..] empty = "";
		auto (r3, z3) = empty.decode_rune(0);
		auto (r4, z4) = trunc.decode_rune(99);
		if (r3 != 0 || z3 != 0 || r4 != 0 || z4 != 0) {
			return 3;
		}
	}
	return 0;
}

int test_helpers() {
	if (!utf8_valid_rune(0x1F4A9) || utf8_valid_rune(0xD800) || utf8_valid_rune(0x110000)) {
		return 1;
	}
	if (!utf8_rune_start('A') || !utf8_rune_start(0xC3) || utf8_rune_start(0xA9)) {
		return 2;
	}
	if (utf8_rune_len((uint32_t)'A') != 1 || utf8_rune_len(0xE9) != 2 || utf8_rune_len(0x1F4A9) != 4 || utf8_rune_len(0xD800) != -1) {
		return 3;
	}
	{
		const char[..] s = "a\xC3\xA9\xF0\x9F\x92\xA9";
		if (s.rune_count() != 3) {
			return 4;
		}
	}
	{
		const char[..] bad = "\xC0\xAF";
		/* overlong */
		if (bad.rune_count() != 2) {
			return 5;
		}
	}
	return 0;
}

int test_complete_len() {
	const char[..] euro = "\xE2\x82\xAC";
	/* U+20AC */
	const char[..] trunc = "\xE2\x82";
	const char[..] mixed = "a\xE2\x82";
	if (euro.complete_len() != 3) {
		return 1;
	}
	if (trunc.complete_len() != 0) {
		return 2;
	}
	if (mixed.complete_len() != 1) {
		return 3;
	}
	{
		const char[..] empty = "";
		if (empty.complete_len() != 0) {
			return 4;
		}
	}
	return 0;
}

int utf8_pkg_run() {
	assert(test_ascii_roundtrip() == 0);
	assert(test_multibyte() == 0);
	assert(test_nav() == 0);
	assert(test_strict_reject() == 0);
	assert(test_width() == 0);
	assert(test_encode_surrogate() == 0);
	assert(test_tolerant_trunc() == 0);
	assert(test_helpers() == 0);
	assert(test_complete_len() == 0);
	return 0;
}

int main() {
	return utf8_pkg_run();
}
