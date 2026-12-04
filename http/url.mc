// URL handling is shared by the native transports so redirect policy is the
// same on every platform.
import "utf8";
#include <stddef.h>
#include <stdint.h>

static struct HttpUrl {
	size_t host_start;
	size_t host_end;
	size_t authority_end;
	size_t path_end;
	size_t end;
	int port;
	bool secure;
};

static bool http_hex(char c) {
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static bool http_url_bytes(const char[..] s) {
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
			if (len(s)-i < 3 || !http_hex(s[i + 1]) || !http_hex(s[i + 2])) {
				return false;
			}
			i += 2;
		}
	}
	return true;
}

static bool http_url_host_char(char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_';
}

static bool http_url_parse(const char[..] text, HttpUrl* out) {
	size_t start = 0;
	bool secure = false;
	if (!http_url_bytes(text)) {
		return false;
	}
	if (len(text) >= 7 && http_name_equal(text[0 .. 7], "http://")) {
		start = 7;
	} else if (len(text) >= 8 && http_name_equal(text[0 .. 8], "https://")) {
		start = 8;
		secure = true;
	} else {
		return false;
	}
	size_t end = start;
	while (end < len(text) && text[end] != '/' && text[end] != '?' && text[end] != '#') {
		end++;
	}
	if (end == start) {
		return false;
	}
	size_t host_end = start;
	if (text[start] == '[') {
		host_end++;
		while (host_end < end && text[host_end] != ']') {
			char c = text[host_end];
			if (!http_hex(c) && c != ':' && c != '.') {
				return false;
			}
			host_end++;
		}
		if (host_end == start + 1 || host_end == end) {
			return false;
		}
		host_end++;
	} else {
		while (host_end < end && text[host_end] != ':') {
			if (!http_url_host_char(text[host_end])) {
				return false;
			}
			host_end++;
		}
		if (host_end == start) {
			return false;
		}
	}
	int port = 80;
	if (secure) {
		port = 443;
	}
	if (host_end < end) {
		if (text[host_end] != ':' || host_end + 1 == end) {
			return false;
		}
		port = 0;
		for (size_t i = host_end + 1; i < end; i++) {
			if (text[i] < '0' || text[i] > '9') {
				return false;
			}
			port = port * 10 + (text[i] - '0');
			if (port > 65535) {
				return false;
			}
		}
		if (port == 0) {
			return false;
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
	return true;
}

static bool http_same_origin(const char[..] a_text, const HttpUrl* a, const char[..] b_text, const HttpUrl* b) {
	return a.secure == b.secure && a.port == b.port && http_name_equal(a_text[a.host_start .. a.host_end], b_text[b.host_start .. b.host_end]);
}

// Remove RFC 3986 dot segments without collapsing ordinary repeated slashes.
static(char[..], int) http_url_normalize([[region]] Pool* p, const char[..] url) {
	HttpUrl parsed = { 0 };
	if (!http_url_parse(url, &parsed)) {
		return (http_empty(), HttpInvalid);
	}
	if (parsed.end == ~(size_t)0) {
		return (http_empty(), HttpMemory);
	}
	char[..] result = p.alloc(char, parsed.end + 1);
	if (ptr(result) == NULL) {
		return (http_empty(), HttpMemory);
	}
	size_t n = 0;
	for (; n < parsed.authority_end; n++) {
		result[n] = url[n];
	}
	size_t floor = n;
	size_t i = parsed.authority_end;
	while (i < parsed.path_end) {
		size_t left = parsed.path_end - i;
		if (left >= 3 && url[i] == '/' && url[i + 1] == '.' && url[i + 2] == '/') {
			i += 2;
			continue;
		}
		if (left == 2 && url[i] == '/' && url[i + 1] == '.') {
			result[n++] = '/';
			i += 2;
			continue;
		}
		if (left >= 4 && url[i] == '/' && url[i + 1] == '.' && url[i + 2] == '.' && url[i + 3] == '/') {
			i += 3;
			while (n > floor && result[n - 1] != '/') {
				n--;
			}
			if (n > floor) {
				n--;
			}
			continue;
		}
		if (left == 3 && url[i] == '/' && url[i + 1] == '.' && url[i + 2] == '.') {
			while (n > floor && result[n - 1] != '/') {
				n--;
			}
			if (n > floor) {
				n--;
			}
			result[n++] = '/';
			i += 3;
			continue;
		}
		if (url[i] == '/') {
			result[n++] = url[i++];
		}
		while (i < parsed.path_end && url[i] != '/') {
			result[n++] = url[i++];
		}
	}
	for (i = parsed.path_end; i < parsed.end; i++) {
		result[n++] = url[i];
	}
	return (result[0 .. n], HttpOk);
}

// Resolve a Location against an absolute URL, discarding the fragment.
static(char[..], int) http_url_resolve([[region]] Pool* p, const char[..] base, const char[..] location) {
	HttpUrl parsed = { 0 };
	if (!http_url_parse(base, &parsed) || !http_url_bytes(location)) {
		return (http_empty(), HttpInvalid);
	}
	size_t end = 0;
	while (end < len(location) && location[end] != '#') {
		end++;
	}
	size_t path_end = 0;
	while (path_end < end && location[path_end] != '?') {
		path_end++;
	}
	bool absolute = false;
	for (size_t i = 0; i < path_end && location[i] != '/'; i++) {
		if (location[i] == ':') {
			absolute = true;
			break;
		}
	}
	char[..] combined = { 0 };
	if (absolute) {
		if (!p.copy(&combined, location[0 .. end])) {
			return (http_empty(), HttpMemory);
		}
	} else if (path_end >= 2 && location[0] == '/' && location[1] == '/') {
		const char[..] scheme = "http:";
		if (parsed.secure) {
			scheme = "https:";
		}
		if (!p.copy(&combined, scheme) || !p.append(&combined, location[0 .. end])) {
			return (http_empty(), HttpMemory);
		}
	} else {
		if (!p.copy(&combined, base[0 .. parsed.authority_end])) {
			return (http_empty(), HttpMemory);
		}
		if (path_end == 0) {
			if (!p.append(&combined, base[parsed.authority_end .. parsed.path_end])) {
				return (http_empty(), HttpMemory);
			}
			if (end == 0 && !p.append(&combined, base[parsed.path_end .. parsed.end])) {
				return (http_empty(), HttpMemory);
			}
		} else if (location[0] != '/') {
			size_t dir_end = parsed.path_end;
			while (dir_end > parsed.authority_end && base[dir_end - 1] != '/') {
				dir_end--;
			}
			if (dir_end == parsed.authority_end) {
				if (!p.append(&combined, "/")) {
					return (http_empty(), HttpMemory);
				}
			} else if (!p.append(&combined, base[parsed.authority_end .. dir_end])) {
				return (http_empty(), HttpMemory);
			}
		}
		if (!p.append(&combined, location[0 .. end])) {
			return (http_empty(), HttpMemory);
		}
	}
	return http_url_normalize(p, combined);
}
