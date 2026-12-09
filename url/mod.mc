// HTTP(S) URL parse, normalize, resolve, and percent helpers.
// Url holds offsets into the caller's text — not owned strings. Accessor
// methods (.scheme/.host/.path/.query) and url_query_get return views into
// that text (or into the query argument); they must not outlive it.
// url_encode / url_decode / url_normalize / url_resolve mint into a caller
// Pool*; results die with that pool (or p.reset / p.free). No userinfo;
// fragment discarded on resolve.
#include <str>
#include <utf8>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

enum {
	UrlOk = 0,
	UrlInvalid = 1,
	UrlMemory = 2
};

// Offsets into the parsed text. path_end is before '?'; end is before '#'.
struct Url {
	size_t host_start;
	size_t host_end;
	size_t authority_end;
	size_t path_end;
	size_t end;
	int port;
	bool secure;
};

static char[..] url_empty() {
	return ranged((char*)0, 0);
}

static char url_lower(char c) {
	if (c >= 'A' && c <= 'Z') {
		return (char)(c + ('a' - 'A'));
	}
	return c;
}

static bool url_name_equal(const char[..] a, const char[..] b) {
	if (len(a) != len(b)) {
		return false;
	}
	if (len(a) != 0 && (ptr(a) == NULL || ptr(b) == NULL)) {
		return false;
	}
	for (size_t i = 0; i < len(a); i++) {
		if (url_lower(a[i]) != url_lower(b[i])) {
			return false;
		}
	}
	return true;
}

static bool url_hex(char c) {
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static int url_hex_value(char c) {
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

static char url_hex_digit(unsigned int value) {
	return (char)(value < 10 ? ('0' + value) : ('A' + (value - 10)));
}

// Reject controls, backslash, and malformed % escapes. Requires UTF-8.
bool url_bytes_ok(const char[..] s) {
	if (len(s) != 0 && ptr(s) == NULL) {
		return false;
	}
	if (!s.is_utf8()) {
		return false;
	}
	for (size_t i = 0; i < len(s); i++) {
		char c = s[i];
		if (c <= 32 || c == 127 || c == '\\') {
			return false;
		}
		if (c == '%') {
			if (len(s) - i < 3 || !url_hex(s[i + 1]) || !url_hex(s[i + 2])) {
				return false;
			}
			i += 2;
		}
	}
	return true;
}

static bool url_host_char(char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		c == '-' || c == '.' || c == '_';
}

// Parse an absolute http:// or https:// URL. No userinfo. Fragment is ignored in end.
(Url, int) url_parse(const char[..] text) {
	Url out = {
		0
	};
	size_t start = 0;
	bool secure = false;

	if (!url_bytes_ok(text)) {
		return (out, UrlInvalid);
	}
	if (len(text) >= 7 && url_name_equal(text[0 .. 7], "http://")) {
		start = 7;
	} else if (len(text) >= 8 && url_name_equal(text[0 .. 8], "https://")) {
		start = 8;
		secure = true;
	} else {
		return (out, UrlInvalid);
	}
	size_t end = start;
	while (end < len(text) && text[end] != '/' && text[end] != '?' && text[end] != '#') {
		end++;
	}
	if (end == start) {
		return (out, UrlInvalid);
	}
	size_t host_end = start;
	if (text[start] == '[') {
		host_end++;
		while (host_end < end && text[host_end] != ']') {
			char c = text[host_end];
			if (!url_hex(c) && c != ':' && c != '.') {
				return (out, UrlInvalid);
			}
			host_end++;
		}
		if (host_end == start + 1 || host_end == end) {
			return (out, UrlInvalid);
		}
		host_end++;
	} else {
		while (host_end < end && text[host_end] != ':') {
			if (!url_host_char(text[host_end])) {
				return (out, UrlInvalid);
			}
			host_end++;
		}
		if (host_end == start) {
			return (out, UrlInvalid);
		}
	}
	int port = 80;
	if (secure) {
		port = 443;
	}
	if (host_end < end) {
		if (text[host_end] != ':' || host_end + 1 == end) {
			return (out, UrlInvalid);
		}
		port = 0;
		for (size_t i = host_end + 1; i < end; i++) {
			if (text[i] < '0' || text[i] > '9') {
				return (out, UrlInvalid);
			}
			port = port * 10 + (text[i] - '0');
			if (port > 65535) {
				return (out, UrlInvalid);
			}
		}
		if (port == 0) {
			return (out, UrlInvalid);
		}
	}
	size_t path_end = end;
	while (path_end < len(text) && text[path_end] != '?' && text[path_end] != '#') {
		path_end++;
	}
	size_t url_end = path_end;
	while (url_end < len(text) && text[url_end] != '#') {
		url_end++;
	}
	out.host_start = start;
	out.host_end = host_end;
	out.authority_end = end;
	out.path_end = path_end;
	out.end = url_end;
	out.port = port;
	out.secure = secure;
	return (out, UrlOk);
}

// View into text; must not outlive it. text must be the string passed to url_parse.
const char[..] (const Url* u).scheme(const char[..] text) {
	if (u.secure) {
		return text[0 .. 5];
	}
	return text[0 .. 4];
}

// View into text; must not outlive it.
const char[..] (const Url* u).host(const char[..] text) {
	return text[u.host_start .. u.host_end];
}

// View into text, or literal "/"; must not outlive text when non-literal.
const char[..] (const Url* u).path(const char[..] text) {
	if (u.path_end == u.authority_end) {
		return "/";
	}
	return text[u.authority_end .. u.path_end];
}

// Query without leading '?'. Empty when absent. View into text; must not outlive it.
const char[..] (const Url* u).query(const char[..] text) {
	if (u.path_end >= u.end || text[u.path_end] != '?') {
		return "";
	}
	return text[(u.path_end + 1) .. u.end];
}

bool url_same_origin(const char[..] a_text, const Url* a, const char[..] b_text, const Url* b) {
	return a.secure == b.secure && a.port == b.port &&
		url_name_equal(a_text[a.host_start .. a.host_end], b_text[b.host_start .. b.host_end]);
}

static bool url_unreserved(char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		c == '-' || c == '.' || c == '_' || c == '~';
}

// Percent-encode bytes that are not RFC 3986 unreserved. Result is minted into p.
(char[..], int) url_encode(Pool* p, const char[..] s) {
	char[..] out = {
		0
	};
	if (p == NULL) {
		return (url_empty(), UrlInvalid);
	}
	if (len(s) != 0 && ptr(s) == NULL) {
		return (url_empty(), UrlInvalid);
	}
	for (size_t i = 0; i < len(s); i++) {
		char c = s[i];
		if (url_unreserved(c)) {
			if (!p.push(&out, c)) {
				return (url_empty(), UrlMemory);
			}
		} else {
			char esc[3] = {
				'%',
				url_hex_digit((unsigned int)((c & 0xFF) >> 4)),
				url_hex_digit((unsigned int)(c & 0x0F))
			};
			if (!p.append(&out, ranged(esc, 3))) {
				return (url_empty(), UrlMemory);
			}
		}
	}
	return (out, UrlOk);
}

// Decode %XX sequences. '+' is left as '+'. Result is minted into p.
(char[..], int) url_decode(Pool* p, const char[..] s) {
	char[..] out = {
		0
	};
	if (p == NULL) {
		return (url_empty(), UrlInvalid);
	}
	if (len(s) != 0 && ptr(s) == NULL) {
		return (url_empty(), UrlInvalid);
	}
	for (size_t i = 0; i < len(s); i++) {
		char c = s[i];
		if (c == '%') {
			if (i + 2 >= len(s)) {
				return (url_empty(), UrlInvalid);
			}
			int hi = url_hex_value(s[i + 1]);
			int lo = url_hex_value(s[i + 2]);
			if (hi < 0 || lo < 0) {
				return (url_empty(), UrlInvalid);
			}
			if (!p.push(&out, (char)((hi << 4) | lo))) {
				return (url_empty(), UrlMemory);
			}
			i += 2;
		} else if (!p.push(&out, c)) {
			return (url_empty(), UrlMemory);
		}
	}
	return (out, UrlOk);
}

// First matching key in a query string (no leading '?'). Values are not decoded.
// On success the value is a view into query; it must not outlive query.
(const char[..], bool) url_query_get(const char[..] query, const char[..] key) {
	size_t i = 0;
	while (i < len(query)) {
		size_t key_start = i;
		while (i < len(query) && query[i] != '=' && query[i] != '&') {
			i++;
		}
		const char[..] k = query[key_start .. i];
		const char[..] v = "";
		if (i < len(query) && query[i] == '=') {
			i++;
			size_t val_start = i;
			while (i < len(query) && query[i] != '&') {
				i++;
			}
			v = query[val_start .. i];
		}
		if (k.eq(key)) {
			return (v, true);
		}
		if (i < len(query) && query[i] == '&') {
			i++;
		}
	}
	return ("", false);
}
