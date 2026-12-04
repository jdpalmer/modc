#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
import "utf8";

static bool http_request_valid(HttpRequest request) {
	HttpUrl parsed = { 0 };
	if (!http_token(request.method) || !http_url_parse(request.url, &parsed) || len(request.body) > (size_t)9223372036854775807l || (len(request.body) != 0 && ptr(request.body) == NULL) || (len(request.headers) != 0 && ptr(request.headers) == NULL)) {
		return false;
	}
	if (http_equal(request.method, "HEAD") && len(request.body) != 0) {
		return false;
	}
	for (size_t i = 0; i < len(request.headers); i++) {
		const HttpHeader* h = &request.headers[i];
		if (!http_token(h.name) || !http_field_value(h.value) || !h.value.is_utf8() || http_name_equal(h.name, "Content-Length") || http_name_equal(h.name, "Transfer-Encoding")) {
			return false;
		}
	}
	return true;
}

// Find the final header block after any informational response blocks.
static(size_t, bool) http_header_start(const char[..] raw) {
	size_t i = 0;
	while (i < len(raw)) {
		size_t end = i;
		while (end < len(raw) && raw[end] != '\n') {
			end++;
		}
		if (end == len(raw) || end - i < 5 || memcmp(ptr(raw[i ..]), "HTTP/", 5) != 0) {
			return (0, false);
		}
		size_t code = i + 5;
		while (code < end && raw[code] != ' ') {
			code++;
		}
		while (code < end && raw[code] == ' ') {
			code++;
		}
		if (end - code < 3 || raw[code] < '0' || raw[code] > '9' || raw[code + 1] < '0' || raw[code + 1] > '9' || raw[code + 2] < '0' || raw[code + 2] > '9' || (end - code > 3 && raw[code + 3] != ' ' && raw[code + 3] != '\r')) {
			return (0, false);
		}
		int status = (raw[code] - '0') * 100 + (raw[code + 1] - '0') * 10 + raw[code + 2] - '0';
		i = end + 1;
		if (status < 100) {
			return (0, false);
		}
		if (status >= 200 || status == 101) {
			return (i, true);
		}
		bool ended = false;
		while (i < len(raw)) {
			end = i;
			while (end < len(raw) && raw[end] != '\n') {
				end++;
			}
			if (end == len(raw)) {
				return (0, false);
			}
			size_t content_end = end;
			if (content_end > i && raw[content_end - 1] == '\r') {
				content_end--;
			}
			ended = content_end == i;
			i = end + 1;
			if (ended) {
				break;
			}
		}
		if (!ended) {
			return (0, false);
		}
	}
	return (0, false);
}

// Return 1 for a field, 0 at the end, and -1 for malformed input.
static int http_next_header(const char[..] raw, size_t* cursor, HttpHeader* out) {
	while (*cursor < len(raw)) {
		size_t start = *cursor;
		size_t end = start;
		while (end < len(raw) && raw[end] != '\n') {
			end++;
		}
		if (end == len(raw)) {
			return -1;
		}
		*cursor = end + 1;
		if (end > start && raw[end - 1] == '\r') {
			end--;
		}
		if (end == start) {
			return 0;
		}
		size_t colon = start;
		while (colon < end && raw[colon] != ':') {
			colon++;
		}
		if (colon == end || !http_token(raw[start .. colon])) {
			return -1;
		}
		size_t first = colon + 1;
		while (first < end && (raw[first] == ' ' || raw[first] == '\t')) {
			first++;
		}
		while (end > first && (raw[end - 1] == ' ' || raw[end - 1] == '\t')) {
			end--;
		}
		if (!http_field_value(raw[first .. end])) {
			return -1;
		}
		out.name = raw[start .. colon];
		out.value = raw[first .. end];
		return 1;
	}
	return 0;
}

// Inspect the final response fields without allocating. Duplicate Location is
// rejected to avoid choosing different redirect destinations on each backend.
static(int, size_t, int, const char[..]) http_inspect_headers(const char[..] raw, size_t* used, size_t limit) {
	auto (cursor, found) = http_header_start(raw);
	if (!found) {
		return (HttpTransport, 0, 0, "");
	}
	size_t count = 0;
	const char[..] location = "";
	int locations = 0;
	for (;;) {
		HttpHeader h = { 0 };
		int result = http_next_header(raw, &cursor, &h);
		if (result < 0) {
			return (HttpTransport, 0, 0, "");
		}
		if (result == 0) {
			break;
		}
		if (*used > limit || len(h.name) > limit - *used) {
			return (HttpLimit, 0, 0, "");
		}
		*used += len(h.name);
		if (len(h.value) > limit - *used) {
			return (HttpLimit, 0, 0, "");
		}
		*used += len(h.value);
		if (limit - *used < 4) {
			return (HttpLimit, 0, 0, "");
		}
		*used += 4;
		count++;
		if (http_name_equal(h.name, "Location")) {
			if (locations == 0) {
				location = h.value;
				locations = 1;
			} else {
				locations = 2;
			}
		}
	}
	return (HttpOk, count, locations, location);
}

static(HttpResponse, HttpError) http_mint_response([[region]] Pool* p, int status, const char[..] raw, const char[..] data, size_t count) {
	HttpResponse response = { 0 };
	if (count > ~(size_t)0 / sizeof(HttpHeader)) {
		return (response, http_error(HttpMemory, 0, "response is too large"));
	}
	HttpHeader[..] headers = p.alloc(HttpHeader, count);
	if (count != 0 && ptr(headers) == NULL) {
		return (response, http_error(HttpMemory, 0, "out of memory"));
	}
	auto (cursor, found) = http_header_start(raw);
	if (!found) {
		return (response, http_error(HttpTransport, 0, "invalid response headers"));
	}
	for (size_t i = 0; i < count; i++) {
		HttpHeader h = { 0 };
		if (http_next_header(raw, &cursor, &h) != 1) {
			return (response, http_error(HttpTransport, 0, "invalid response headers"));
		}
		char[..] name = { 0 };
		char[..] value = { 0 };
		if (!p.copy(&name, h.name) || !p.copy(&value, h.value)) {
			return (response, http_error(HttpMemory, 0, "out of memory"));
		}
		headers[i].name = name;
		headers[i].value = value;
	}
	uint8_t[..] body = p.alloc(uint8_t, len(data));
	if (len(data) != 0 && ptr(body) == NULL) {
		return (response, http_error(HttpMemory, 0, "out of memory"));
	}
	if (len(body) != 0) {
		memcpy(ptr(body), ptr(data), len(body));
	}
	response.status = status;
	response.headers = headers;
	response.body = body;
	return (response, http_error(HttpOk, 0, ""));
}

static bool http_redirect_status(int status) {
	return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

static HttpError http_mint_error([[region]] Pool* p, HttpError error) {
	char[..] message = { 0 };
	if (len(error.message) != 0 && !p.copy(&message, error.message)) {
		return http_error(HttpMemory, error.native_code, "out of memory reporting HTTP error");
	}
	error.message = message;
	return error;
}

// Perform a buffered request. Data and diagnostics live in p until p is reset.
(HttpResponse, HttpError) (HttpClient* client).request([[region]] Pool* p, HttpRequest request) {
	HttpResponse empty = { 0 };
	if (p == NULL) {
		return (empty, http_error(HttpInvalid, 0, "null response pool"));
	}
	if (client.native == NULL || !http_request_valid(request)) {
		return (empty, http_mint_error(p, http_error(HttpInvalid, 0, "invalid HTTP request or client")));
	}
	HttpState* state = (HttpState*)client.native;
	size_t header_used = 0;
	int redirects = 0;
	bool forward_headers = true;
	bool drop_entity = false;
	const char[..] method = request.method;
	const uint8_t[..] body = request.body;
	pool scratch {
		auto (first, url_error) = http_url_normalize(&scratch, request.url);
		if (url_error != HttpOk) {
			return (empty, http_mint_error(p, http_error(url_error, 0, "invalid URL or out of memory")));
		}
		const char[..] current = first;
		for (;;) {
			HttpExchange exchange = { 0 };
			defer release(&exchange.headers);
			defer release(&exchange.body);
			HttpError error = http_backend_exchange(state, method, current, request.headers, body, forward_headers, drop_entity, &exchange);
			if (error.code != HttpOk) {
				return (empty, http_mint_error(p, error));
			}
			auto (inspection, count, locations, location) = http_inspect_headers(exchange.headers, &header_used, state.options.max_headers);
			if (inspection == HttpLimit) {
				return (empty, http_mint_error(p, http_error(HttpLimit, 0, "response header limit exceeded")));
			}
			if (inspection != HttpOk || exchange.status < 100 || exchange.status > 999) {
				return (empty, http_mint_error(p, http_error(HttpTransport, 0, "invalid response headers or status")));
			}
			if (!http_redirect_status(exchange.status) || locations == 0) {
				auto (response, response_error) = http_mint_response(p, exchange.status, exchange.headers, exchange.body, count);
				return (response, http_mint_error(p, response_error));
			}
			if (locations != 1) {
				return (empty, http_mint_error(p, http_error(HttpTransport, 0, "ambiguous redirect location")));
			}
			if (redirects >= state.options.max_redirects) {
				return (empty, http_mint_error(p, http_error(HttpLimit, 0, "redirect limit exceeded")));
			}
			auto (next, redirect_error) = http_url_resolve(&scratch, current, location);
			if (redirect_error != HttpOk) {
				return (empty, http_mint_error(p, http_error(redirect_error, 0, "invalid redirect or out of memory")));
			}
			HttpUrl before = { 0 };
			HttpUrl after = { 0 };
			if (!http_url_parse(current, &before) || !http_url_parse(next, &after)) {
				return (empty, http_mint_error(p, http_error(HttpInvalid, 0, "invalid redirect URL")));
			}
			if (before.secure && !after.secure) {
				return (empty, http_mint_error(p, http_error(HttpInvalid, 0, "HTTPS downgrade refused")));
			}
			if (!http_same_origin(current, &before, next, &after)) {
				forward_headers = false;
			}
			if (((exchange.status == 301 || exchange.status == 302) && http_equal(method, "POST")) || (exchange.status == 303 && !http_equal(method, "HEAD"))) {
				method = "GET";
				body = ranged((const uint8_t*)0, 0);
				drop_entity = true;
			}
			current = next;
			redirects++;
		}
	}
}

// Convenience GET using default options.
(HttpResponse, HttpError) http_get([[region]] Pool* p, const char[..] url) {
	HttpResponse empty = { 0 };
	if (p == NULL) {
		return (empty, http_error(HttpInvalid, 0, "null response pool"));
	}
	auto (client, error) = http_client_open(http_options());
	if (error.code != HttpOk) {
		return (empty, http_mint_error(p, error));
	}
	defer client.close();
	HttpRequest request = { 0 };
	request.method = "GET";
	request.url = url;
	return client.request(p, request);
}
