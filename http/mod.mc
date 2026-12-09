// Buffered HTTP client. Response headers/body and error messages that are not
// string literals are minted into the caller Pool* passed to the request APIs;
// they die with that pool (or p.reset / p.free). Request fields are borrowed
// only until the blocking call returns.
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// A single HTTP field. Repeated names are represented by separate entries.
struct HttpHeader {
	const char[..] name;
	const char[..] value;
};

// Request data is borrowed until the blocking operation returns.
struct HttpRequest {
	const char[..] method;
	const char[..] url;
	const HttpHeader[..] headers;
	const uint8_t[..] body;
};

// Status and headers are available even for HTTP 4xx and 5xx responses.
struct HttpResponse {
	int status;
	HttpHeader[..] headers;
	uint8_t[..] body;
};

// Error categories returned independently for each operation.
enum {
	HttpOk = 0,
	HttpInvalid = 1,
	HttpMemory = 2,
	HttpTransport = 3,
	HttpTls = 4,
	HttpTimeout = 5,
	HttpLimit = 6
};

// The message is diagnostic; code is the stable category.
struct HttpError {
	int code;
	int native_code;
	const char[..] message;
};

// Zero-initialized clients are closed. Do not copy an open client.
struct HttpClient {
	static void* native;
};

// Limits are per request. Timeouts are in milliseconds.
// max_redirects is follow hops; 0 returns the first redirect response.
struct HttpOptions {
	int connect_timeout_ms;
	int io_timeout_ms;
	size_t max_body;
	size_t max_headers;
	int max_redirects;
};

static struct HttpState {
	void* backend;
	HttpOptions options;
};

static struct HttpExchange {
	int status;
	char[..] headers;
	char[..] body;
};

static HttpError http_error(int category, int native, const char[..] message) {
	HttpError e = {
		category,
		native,
		message
	};
	return e;
}

// Return the default connection, I/O, buffering, and redirect limits.
HttpOptions http_options() {
	HttpOptions o = {
		10000,
		30000,
		8 * 1024 * 1024,
		64 * 1024,
		10
	};
	return o;
}

static char http_lower(char c) {
	if (c >= 'A' && c <= 'Z') {
		return (char)(c + ('a' - 'A'));
	}
	return c;
}

static char[..] http_empty() {
	return ranged((char*)0, 0);
}

static bool http_name_equal(const char[..] a, const char[..] b) {
	if (len(a) != len(b)) {
		return false;
	}
	if (len(a) != 0 && (ptr(a) == NULL || ptr(b) == NULL)) {
		return false;
	}
	for (size_t i = 0; i < len(a); i++) {
		if (http_lower(a[i]) != http_lower(b[i])) {
			return false;
		}
	}
	return true;
}

static bool http_equal(const char[..] a, const char[..] b) {
	return len(a) == len(b) && (len(a) == 0 || (ptr(a) != NULL && ptr(b) != NULL && memcmp(ptr(a), ptr(b), len(a)) == 0));
}

// Find the first matching field, comparing ASCII names without regard to case.
// Iterate response.headers directly to inspect all repeated fields.
(const char[..], bool) (const HttpResponse* r).header(const char[..] name) {
	for (size_t i = 0; i < len(r.headers); i++) {
		if (http_name_equal(r.headers[i].name, name)) {
			return (r.headers[i].value, true);
		}
	}
	return ("", false);
}

static bool http_token_char(char c) {
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '!' || c == '#' || c == '$' || c == '%' || c == '&' || c == '\'' || c == '*' || c == '+' || c == '-' || c == '.' || c == '^' || c == '_' || c == '`' || c == '|' || c == '~';
}

static bool http_token(const char[..] s) {
	if (len(s) == 0 || ptr(s) == NULL) {
		return false;
	}
	for (size_t i = 0; i < len(s); i++) {
		if (!http_token_char(s[i])) {
			return false;
		}
	}
	return true;
}

static bool http_field_value(const char[..] s) {
	if (len(s) != 0 && ptr(s) == NULL) {
		return false;
	}
	for (size_t i = 0; i < len(s); i++) {
		char c = s[i];
		if ((c < 32 && c != 9) || c == 127) {
			return false;
		}
	}
	return true;
}
