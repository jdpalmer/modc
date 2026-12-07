// str — length-aware char[..] helpers and cstr_* C boundary APIs.
//
// char[..] is like char *: ptr+len(+cap); ownership is convention (no auto free).
// Prefer char[..] in structs/APIs; convert foreign NUL char* once (str_from_cstr).
//
// Heap-owned headers (malloc/realloc): str_dup, str_free, str_reserve, str_append,
// str_append_byte, str_set — thin wrappers over builtin reserve/append/push/
// release. Only free/realloc headers these created (or that you treat as malloc
// owners). Never str_free a literal, subslice, or pool view.
// Region builds: `pool p { … }` (auto-freed at block end).
//
// Preconditions (caller bugs are not swallowed):
//   char dst[] + cap — when cap > 0, dst is writable; cap == 0 or dst == NULL is
//     sizing-only on cstr_write (strlcpy-style): no write, return required length.
//
// Semantic NULL (documented, not bugs):
//   str_from_cstr(NULL) and str_eq_cstr(a, NULL) treat NULL C strings as empty.
//   str_free(NULL) / mutators with NULL s are no-ops / false.
//
// API: char[..] reader methods — eq, cmp, find, trim, …; *_cstr reads const char*.
//      Prefer method form for literals (s.eq("x")); factories/mutators stay str_*.
//      str_from_cstr / *_cstr are for foreign NUL-terminated const char*.
//      cstr_* — write into caller char[N] (NUL-terminated C boundary).
//
// Export: cstr_write(buf, s) on fixed char[N]; cstr_zlen(buf) / cstr_reset(buf) same.
//   Three-arg cstr_* forms for sizing-only (cap==0 / dst==NULL) and open arrays.
//
// s.split_once(delims) → (token, rest); no delimiter → (s, empty).
// find / ifind / rfind / irfind: empty needle → (true, hay[0..0]) or
//   hay[hlen..hlen] for reverse on non-empty hay.
// icmp / ifind / irfind: ASCII case fold only (not Unicode).
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Lowercase an ASCII byte; other bytes unchanged.
static char str_byte_tolower(char c) {
	if (c >= 'A' && c <= 'Z') {
		return (char)(c + ('a' - 'A'));
	}
	return c;
}

// True when c appears in the delimiter/view set.
static bool str_byte_in(const char[..] set, char c) {
	for (size_t i = 0; i < len(set); i++) {
		if (set[i] == c) {
			return true;
		}
	}
	return false;
}

// True for ASCII whitespace bytes.
static bool str_is_space(char c) {
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Empty view (zero length; ptr is NULL).
char[..] str_empty() {
	return ranged((char*)0, 0);
}

// View over [p, p+n); p may be NULL only when n is 0.
char[..] str_from_bytes([[borrows]] const char* p, size_t n) {
	return ranged((char*)p, n);
}

// View over a NUL-terminated C string; NULL yields empty.
char[..] str_from_cstr([[borrows]] const char* p) {
	if (p == NULL) {
		return str_empty();
	}
	return ranged((char*)p, strlen(p));
}

// Malloc a copy of src (len == cap). Empty src → empty (no alloc).
// Caller owns the result: str_free when done. Do not str_free views into
// literals, stack, pool, or subslices.
// Result+ok order matches path_join / file_open: (value, bool).
[[provides]] (char[..], bool) str_dup(const char[..] src) {
	size_t n = len(src);
	if (n == 0) {
		return (str_empty(), true);
	}
	char* p = malloc(n);
	if (p == NULL) {
		return (str_empty(), false);
	}
	memcpy(p, ptr(src), n);
	return (ranged(p, n), true);
}

// release(*s). NULL s is a no-op.
// Only for malloc-owned headers (str_dup / str_reserve growth / hand-owned).
void str_free([[releases]] char[..]* s) {
	release(s);
}

// Grow capacity to at least need (realloc). Length unchanged. NULL s → false.
bool str_reserve(char[..]* s, size_t need) {
	return reserve(s, need);
}

// Append extra onto *s (may realloc). NULL s → false.
bool str_append(char[..]* s, const char[..] extra) {
	return append(s, extra);
}

// Append one byte onto *s.
bool str_append_byte(char[..]* s, char c) {
	return push(s, c);
}

// Replace *s contents with src. Reuses capacity when it fits; otherwise
// mallocs a fresh block (safe if src aliases *s). Empty src keeps capacity.
bool str_set(char[..]* s, const char[..] src) {
	if (s == NULL) {
		return false;
	}
	size_t n = len(src);
	void* base = ptr(*s);
	if (n == 0) {
		if (base != NULL) {
			*s = ranged(*s, 0, cap(*s));
		} else {
			*s = str_empty();
		}
		return true;
	}
	if (base != NULL && n <= cap(*s)) {
		memmove(ptr(*s), ptr(src), n);
		*s = ranged(*s, n, cap(*s));
		return true;
	}
	char* p = malloc(n);
	if (p == NULL) {
		return false;
	}
	memcpy(p, ptr(src), n);
	if (base != NULL) {
		free(base);
	}
	*s = ranged(p, n);
	return true;
}

// True when the view has length zero.
bool (const char[..] s).is_empty() {
	return len(s) == 0;
}

// Byte-wise equality of two views.
bool (const char[..] a).eq(const char[..] b) {
	size_t n = len(a);
	if (n != len(b)) {
		return false;
	}
	return memcmp(ptr(a), ptr(b), n) == 0;
}

// Equality against a NUL-terminated C string.
bool str_eq_cstr(const char[..] a, const char* z) {
	if (z == NULL) {
		return len(a) == 0;
	}
	size_t n = strlen(z);
	if (n != len(a)) {
		return false;
	}
	return memcmp(ptr(a), z, n) == 0;
}

// memcmp-style ordering; shorter view sorts first when prefixes match.
int (const char[..] a).cmp(const char[..] b) {
	size_t n = len(a);
	if (len(b) < n) {
		n = len(b);
	}
	if (n != 0) {
		int r = memcmp(ptr(a), ptr(b), n);
		if (r != 0) {
			return r;
		}
	}
	if (len(a) < len(b)) {
		return -1;
	}
	if (len(a) > len(b)) {
		return 1;
	}
	return 0;
}

// Case-insensitive ASCII byte compare; shorter view sorts first when prefixes match.
int (const char[..] a).icmp(const char[..] b) {
	size_t n = len(a);
	if (len(b) < n) {
		n = len(b);
	}
	for (size_t i = 0; i < n; i++) {
		char ca = str_byte_tolower(a[i]);
		char cb = str_byte_tolower(b[i]);
		if (ca != cb) {
			return (int)ca - (int)cb;
		}
	}
	if (len(a) < len(b)) {
		return -1;
	}
	if (len(a) > len(b)) {
		return 1;
	}
	return 0;
}

// True when s begins with prefix.
bool (const char[..] s).starts_with(const char[..] prefix) {
	size_t n = len(prefix);
	if (n > len(s)) {
		return false;
	}
	return memcmp(ptr(s), ptr(prefix), n) == 0;
}

// starts_with against a C string.
bool str_starts_with_cstr(const char[..] s, const char* prefix) {
	return s.starts_with(str_from_cstr(prefix));
}

// True when s ends with suffix.
bool (const char[..] s).ends_with(const char[..] suffix) {
	size_t n = len(suffix);
	if (n > len(s)) {
		return false;
	}
	return memcmp(ptr(s[(len(s)-n) ..]), ptr(suffix), n) == 0;
}

// First occurrence of needle in hay; (false, empty) when missing.
(bool, const? char[..]) ([[borrows]] const? char[..] hay).find(const char[..] needle) {
	size_t hlen = len(hay);
	size_t nlen = len(needle);
	if (nlen == 0) {
		return (true, hay[0 .. 0]);
	}
	if (nlen > hlen) {
		return (false, str_empty());
	}
	for (size_t i = 0; i + nlen <= hlen; i++) {
		if (memcmp(ptr(hay[i ..]), ptr(needle), nlen) == 0) {
			return (true, hay[i .. i + nlen]);
		}
	}
	return (false, str_empty());
}

// Last occurrence of needle in hay.
(bool, const? char[..]) ([[borrows]] const? char[..] hay).rfind(const char[..] needle) {
	size_t hlen = len(hay);
	size_t nlen = len(needle);
	if (nlen == 0) {
		if (hlen == 0) {
			return (true, hay[0 .. 0]);
		}
		return (true, hay[hlen .. hlen]);
	}
	if (nlen > hlen) {
		return (false, str_empty());
	}
	for (size_t i = hlen - nlen;; i--) {
		if (memcmp(ptr(hay[i ..]), ptr(needle), nlen) == 0) {
			return (true, hay[i .. i + nlen]);
		}
		if (i == 0) {
			break;
		}
	}
	return (false, str_empty());
}

// Case-insensitive forward search.
(bool, const? char[..]) ([[borrows]] const? char[..] hay).ifind(const char[..] needle) {
	size_t hlen = len(hay);
	size_t nlen = len(needle);
	if (nlen == 0) {
		return (true, hay[0 .. 0]);
	}
	if (nlen > hlen) {
		return (false, str_empty());
	}
	for (size_t i = 0; i + nlen <= hlen; i++) {
		bool match = true;
		for (size_t j = 0; j < nlen; j++) {
			char hc = str_byte_tolower(hay[i + j]);
			char nc = str_byte_tolower(needle[j]);
			if (hc != nc) {
				match = false;
				break;
			}
		}
		if (match) {
			return (true, hay[i .. i + nlen]);
		}
	}
	return (false, str_empty());
}

// Case-insensitive reverse search.
(bool, const? char[..]) ([[borrows]] const? char[..] hay).irfind(const char[..] needle) {
	size_t hlen = len(hay);
	size_t nlen = len(needle);
	if (nlen == 0) {
		if (hlen == 0) {
			return (true, hay[0 .. 0]);
		}
		return (true, hay[hlen .. hlen]);
	}
	if (nlen > hlen) {
		return (false, str_empty());
	}
	for (size_t i = hlen - nlen;; i--) {
		bool match = true;
		for (size_t j = 0; j < nlen; j++) {
			char hc = str_byte_tolower(hay[i + j]);
			char nc = str_byte_tolower(needle[j]);
			if (hc != nc) {
				match = false;
				break;
			}
		}
		if (match) {
			return (true, hay[i .. i + nlen]);
		}
		if (i == 0) {
			break;
		}
	}
	return (false, str_empty());
}

// Empty dst (NUL at index 0). Requires writable dst when cap > 0.
overload void cstr_reset(char dst[], size_t cap) {
	if (cap == 0 || dst == NULL) {
		return;
	}
	char[..] room = ranged(dst, cap);
	room[0] = '\0';
}

// cstr_reset on fixed char[N] / char[..] buffer.
overload void cstr_reset(char[..] dst) {
	cstr_reset(ptr(dst), cap(dst));
}

// Length of the filled prefix before the first NUL (capped by cap).
overload size_t cstr_zlen(char dst[], size_t cap) {
	size_t i = 0;
	if (cap == 0 || dst == NULL) {
		return 0;
	}
	char[..] room = ranged(dst, cap);
	while (i < cap && room[i] != '\0') {
		i = i + 1;
	}
	return i;
}

// cstr_zlen on fixed char[N] / char[..] buffer.
overload size_t cstr_zlen(char[..] dst) {
	return cstr_zlen(ptr(dst), cap(dst));
}

// Write view into dst (strlcpy-style). Always NUL-terminates when cap > 0.
// cap == 0 or dst == NULL: sizing-only (no write). Returns len(src).
overload size_t cstr_write(char dst[], const char[..] src, size_t cap) {
	size_t n = len(src);
	if (cap == 0 || dst == NULL) {
		return n;
	}
	char[..] room = ranged(dst, cap);
	if (n >= cap) {
		memcpy(dst, ptr(src), cap - 1);
		room[cap - 1] = '\0';
		return n;
	}
	if (n != 0) {
		memcpy(dst, ptr(src), n);
	}
	room[n] = '\0';
	return n;
}

// Write view into fixed char[N] / char[..]; room is cap(dst).
overload size_t cstr_write(char[..] dst, const char[..] src) {
	return cstr_write(ptr(dst), src, cap(dst));
}

// Split at the first byte in delims; no delimiter → (s, empty).
(const? char[..], const? char[..]) ([[borrows]] const? char[..] s).split_once(const char[..] delims) {
	for (size_t i = 0; i < len(s); i++) {
		if (str_byte_in(delims, s[i])) {
			return (s[0 .. i], s[(i + 1) ..]);
		}
	}
	return (s, str_empty());
}

// Trim leading and trailing bytes found in chars.
const? char[..] ([[borrows]] const? char[..] s).trim_set(const char[..] chars) {
	size_t lo = 0;
	while (lo < len(s) && str_byte_in(chars, s[lo])) {
		lo = lo + 1;
	}
	if (lo >= len(s)) {
		return str_empty();
	}
	{
		size_t hi = len(s);
		while (hi > lo && str_byte_in(chars, s[hi - 1])) {
			hi = hi - 1;
		}
		return s[lo .. hi];
	}
}

// Trim leading ASCII whitespace.
const? char[..] ([[borrows]] const? char[..] s).ltrim() {
	size_t i = 0;
	while (i < len(s) && str_is_space(s[i])) {
		i = i + 1;
	}
	return s[i ..];
}

// Trim trailing ASCII whitespace.
const? char[..] ([[borrows]] const? char[..] s).rtrim() {
	size_t n = len(s);
	while (n != 0 && str_is_space(s[n - 1])) {
		n = n - 1;
	}
	return s[0 .. n];
}

// Trim leading and trailing ASCII whitespace.
const? char[..] ([[borrows]] const? char[..] s).trim() {
	size_t lo = 0;
	while (lo < len(s) && str_is_space(s[lo])) {
		lo = lo + 1;
	}
	size_t hi = len(s);
	while (hi > lo && str_is_space(s[hi - 1])) {
		hi = hi - 1;
	}
	return s[lo .. hi];
}

// Strip one trailing LF or CRLF.
const? char[..] ([[borrows]] const? char[..] s).chomp() {
	size_t n = len(s);
	if (n != 0 && s[n - 1] == '\n') {
		n = n - 1;
	}
	if (n != 0 && s[n - 1] == '\r') {
		n = n - 1;
	}
	return s[0 .. n];
}

// Parse base-N integer; optional leading + or -.
(bool, int64_t) (const char[..] s).to_long(int base) {
	if (base < 2 || base > 36 || len(s) == 0) {
		return (false, 0);
	}
	size_t i = 0;
	int neg = 0;
	if (s[0] == '-') {
		neg = 1;
		i = 1;
	} else if (s[0] == '+') {
		i = 1;
	}
	if (i >= len(s)) {
		return (false, 0);
	}
	int64_t v = 0;
	int64_t maxv = 9223372036854775807L / (int64_t)base;
	for (; i < len(s); i++) {
		char c = s[i];
		int digit = 0;
		if (c >= '0' && c <= '9') {
			digit = c - '0';
		} else if (c >= 'a' && c <= 'z') {
			digit = 10 + c - 'a';
		} else if (c >= 'A' && c <= 'Z') {
			digit = 10 + c - 'A';
		} else {
			return (false, 0);
		}
		if (digit >= base) {
			return (false, 0);
		}
		if (v > maxv) {
			return (false, 0);
		}
		v = v * (int64_t)base + (int64_t)digit;
	}
	if (neg) {
		v = -v;
	}
	return (true, v);
}
