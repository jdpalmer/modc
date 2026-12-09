// Dot-segment normalize and relative resolve (RFC 3986 subset for http(s)).
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

// Remove RFC 3986 dot segments without collapsing ordinary repeated slashes.
// Result is minted into p; dies with the pool / reset / free.
(char[..], int) url_normalize(Pool* p, const char[..] url) {
	if (p == NULL) {
		return (url_empty(), UrlInvalid);
	}
	auto (parsed, err) = url_parse(url);
	if (err != UrlOk) {
		return (url_empty(), err);
	}
	if (parsed.end == ~(size_t)0) {
		return (url_empty(), UrlMemory);
	}
	char[..] result = p.alloc(char, parsed.end + 1);
	if (ptr(result) == NULL) {
		return (url_empty(), UrlMemory);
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
	return (result[0 .. n], UrlOk);
}

// Resolve a reference against an absolute http(s) base, discarding the fragment.
// Result is minted into p; dies with the pool / reset / free.
(char[..], int) url_resolve(Pool* p, const char[..] base, const char[..] location) {
	if (p == NULL) {
		return (url_empty(), UrlInvalid);
	}
	auto (parsed, err) = url_parse(base);
	if (err != UrlOk || !url_bytes_ok(location)) {
		return (url_empty(), UrlInvalid);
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
	char[..] combined = {
		0
	};
	if (absolute) {
		if (!p.copy(&combined, location[0 .. end])) {
			return (url_empty(), UrlMemory);
		}
	} else if (path_end >= 2 && location[0] == '/' && location[1] == '/') {
		const char[..] scheme = "http:";
		if (parsed.secure) {
			scheme = "https:";
		}
		if (!p.copy(&combined, scheme) || !p.append(&combined, location[0 .. end])) {
			return (url_empty(), UrlMemory);
		}
	} else {
		if (!p.copy(&combined, base[0 .. parsed.authority_end])) {
			return (url_empty(), UrlMemory);
		}
		if (path_end == 0) {
			if (!p.append(&combined, base[parsed.authority_end .. parsed.path_end])) {
				return (url_empty(), UrlMemory);
			}
			if (end == 0 && !p.append(&combined, base[parsed.path_end .. parsed.end])) {
				return (url_empty(), UrlMemory);
			}
		} else if (location[0] != '/') {
			size_t dir_end = parsed.path_end;
			while (dir_end > parsed.authority_end && base[dir_end - 1] != '/') {
				dir_end--;
			}
			if (dir_end == parsed.authority_end) {
				if (!p.append(&combined, "/")) {
					return (url_empty(), UrlMemory);
				}
			} else if (!p.append(&combined, base[parsed.authority_end .. dir_end])) {
				return (url_empty(), UrlMemory);
			}
		}
		if (!p.append(&combined, location[0 .. end])) {
			return (url_empty(), UrlMemory);
		}
	}
	return url_normalize(p, combined);
}
