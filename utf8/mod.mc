// utf8 — rune decode/encode, navigation, display width, validation.
//
// Byte views are char[..] (ptr+len). Offsets are byte indexes into the view.
// Readers are methods on char[..] (like str/path); encode stays a free function.
// Decode has two modes:
//   s.decode_rune(i) — tolerant editor/display decode; bad bytes yield (b, 1)
//   s.decode_strict(i) / s.is_utf8() — reject overlongs, surrogates, truncated
// s.complete_len() — longest prefix ending on a rune boundary (buffered I/O).
// Encode replaces surrogates / out-of-range with U+FFFD.
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

enum {
	Utf8RuneError = 0xFFFD,
	Utf8MaxBytes = 4
};

static bool utf8_cont(uint32_t c) {
	return (c & 0xC0) == 0x80;
}

// Byte length of a well-formed leading byte (1–4), or 1 for ASCII / invalid.
static size_t utf8_lead_size(char c) {
	if (c < 0x80) {
		return 1;
	}
	if ((c & 0xE0) == 0xC0) {
		return 2;
	}
	if ((c & 0xF0) == 0xE0) {
		return 3;
	}
	if ((c & 0xF8) == 0xF0) {
		return 4;
	}
	return 1;
}

// Next rune start after offset (clamped). Truncated multi-byte → +1.
size_t (const char[..] data).next_offset(size_t offset) {
	if (offset >= len(data)) {
		return offset;
	}
	size_t size = utf8_lead_size(data[offset]);
	if (offset + size > len(data)) {
		return offset + 1;
	}
	return offset + size;
}

// Start of the rune before offset (or 0).
size_t (const char[..] data).prev_offset(size_t offset) {
	if (offset == 0 || len(data) == 0) {
		return 0;
	}
	size_t i = offset - 1;
	if (i >= len(data)) {
		i = len(data) - 1;
	}
	while (i > 0 && (data[i] & 0xC0) == 0x80) {
		i--;
	}
	return i;
}

// Tolerant decode at offset → (rune, byte size). Empty / OOB → (0, 0).
// Invalid or truncated sequences return the first byte as a rune of size 1.
(uint32_t, size_t) (const char[..] data).decode_rune(size_t offset) {
	size_t n = len(data);
	if (offset >= n) {
		return (0, 0);
	}
	char c = data[offset];
	if (c < 0x80) {
		return (c, 1);
	}
	if ((c & 0xE0) == 0xC0 && offset + 1 < n) {
		uint32_t r = (uint32_t)(c & 0x1F) << 6;
		r |= (uint32_t)(data[offset + 1] & 0x3F);
		return (r, 2);
	}
	if ((c & 0xF0) == 0xE0 && offset + 2 < n) {
		uint32_t r = (uint32_t)(c & 0x0F) << 12;
		r |= (uint32_t)(data[offset + 1] & 0x3F) << 6;
		r |= (uint32_t)(data[offset + 2] & 0x3F);
		return (r, 3);
	}
	if ((c & 0xF8) == 0xF0 && offset + 3 < n) {
		uint32_t r = (uint32_t)(c & 0x07) << 18;
		r |= (uint32_t)(data[offset + 1] & 0x3F) << 12;
		r |= (uint32_t)(data[offset + 2] & 0x3F) << 6;
		r |= (uint32_t)(data[offset + 3] & 0x3F);
		return (r, 4);
	}
	return (c, 1);
}

// Strict decode at offset → (rune, size). Failure → (0, 0).
(uint32_t, size_t) (const char[..] data).decode_strict(size_t offset) {
	size_t n = len(data);
	if (offset >= n) {
		return (0, 0);
	}
	uint32_t b0 = data[offset];
	if (b0 < 0x80) {
		return (b0, 1);
	}
	if (b0 < 0xC2 || b0 > 0xF4) {
		return (0, 0);
	}
	uint32_t value = b0 & 0x1F;
	uint32_t min_value = 0x80;
	size_t need = 2;
	if (b0 >= 0xE0 && b0 < 0xF0) {
		value = b0 & 0x0F;
		min_value = 0x800;
		need = 3;
	} else if (b0 >= 0xF0) {
		value = b0 & 0x07;
		min_value = 0x10000;
		need = 4;
	}
	if (n - offset < need) {
		return (0, 0);
	}
	for (size_t i = 1; i < need; i++) {
		uint32_t bi = data[offset + i];
		if (!utf8_cont(bi)) {
			return (0, 0);
		}
		value = (value << 6) | (bi & 0x3F);
	}
	if (value < min_value) {
		return (0, 0);
	}
	if ((value >= 0xD800 && value <= 0xDFFF) || value > 0x10FFFF) {
		return (0, 0);
	}
	return (value, need);
}

// True when data is entirely well-formed UTF-8 (including empty).
bool (const char[..] data).is_utf8() {
	size_t offset = 0;

	while (offset < len(data)) {
		auto (r, used) = data.decode_strict(offset);
		(void)r;
		if (used == 0) {
			return false;
		}
		offset = offset + used;
	}
	return true;
}

// Length of the longest prefix that ends on a rune boundary.
// Incomplete trailing multi-byte sequence is excluded (for buffered I/O).
// Invalid lead before a trail → length up to that lead (exclusive).
size_t (const char[..] data).complete_len() {
	size_t n = len(data);
	size_t trail = 0;
	size_t need = 1;

	if (n == 0) {
		return 0;
	}
	size_t i = n;
	while (i > 0 && trail < 3 && (data[i - 1] & 0xC0) == 0x80) {
		trail = trail + 1;
		i = i - 1;
	}
	if (i == 0) {
		return 0;
	}
	char c = data[i - 1];
	if (c < 0x80) {
		need = 1;
	} else if ((c & 0xE0) == 0xC0) {
		need = 2;
	} else if ((c & 0xF0) == 0xE0) {
		need = 3;
	} else if ((c & 0xF8) == 0xF0) {
		need = 4;
	} else {
		return i - 1;
	}
	if (n - (i - 1) >= need) {
		return n;
	}
	return i - 1;
}

// Encode r into out (needs cap ≥ 4). Returns bytes written, or 0 if cap < 4.
// Surrogates and values > U+10FFFF become U+FFFD.
size_t utf8_encode_rune(uint32_t r, char[..] out) {
	if (cap(out) < 4) {
		return 0;
	}
	if ((r >= 0xD800 && r <= 0xDFFF) || r > 0x10FFFF) {
		r = Utf8RuneError;
	}
	if (r < 0x80) {
		out[0] = (char)r;
		return 1;
	}
	if (r < 0x800) {
		out[0] = (char)(0xC0 | (r >> 6));
		out[1] = (char)(0x80 | (r & 0x3F));
		return 2;
	}
	if (r < 0x10000) {
		out[0] = (char)(0xE0 | (r >> 12));
		out[1] = (char)(0x80 | ((r >> 6) & 0x3F));
		out[2] = (char)(0x80 | (r & 0x3F));
		return 3;
	}
	out[0] = (char)(0xF0 | (r >> 18));
	out[1] = (char)(0x80 | ((r >> 12) & 0x3F));
	out[2] = (char)(0x80 | ((r >> 6) & 0x3F));
	out[3] = (char)(0x80 | (r & 0x3F));
	return 4;
}

// Terminal columns for r (ASCII / CJK width heuristic; controls → 0).
int rune_display_width(uint32_t r) {
	if (r == 0 || r < 32 || (r >= 0x7F && r < 0xA0)) {
		return 0;
	}
	if (r == (uint32_t)'\t') {
		return 1;
	}
	if (r >= 0x1100 &&
		((r <= 0x115F) || (r >= 0x2E80 && r <= 0xA4CF) ||
			(r >= 0xAC00 && r <= 0xD7A3) ||
			(r >= 0xF900 && r <= 0xFAFF) ||
			(r >= 0xFE10 && r <= 0xFE6F) ||
			(r >= 0xFF00 && r <= 0xFF60) ||
			(r >= 0xFFE0 && r <= 0xFFE6) ||
			(r >= 0x20000 && r <= 0x3FFFD))) {
		return 2;
	}
	return 1;
}

// Display columns for data[0..byte_end). Stops on incomplete trailing bytes.
// Zero-width runes are counted as 1 column (editor caret / fill convention).
int (const char[..] data).prefix_cols(size_t byte_end) {
	size_t i = 0;
	int cols = 0;
	size_t n = len(data);

	if (byte_end < n) {
		n = byte_end;
	}
	while (i < n) {
		auto (r, sz) = data.decode_rune(i);
		int w = 0;

		if (sz == 0 || i + sz > n) {
			break;
		}
		w = rune_display_width(r);
		if (w <= 0) {
			w = 1;
		}
		cols += w;
		i += sz;
	}
	return cols;
}
