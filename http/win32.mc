#ifdef _WIN32
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <url>
#pragma modc c_libs(winhttp)

// The ABI check extracts this block to compare it with native headers.
// BEGIN HTTP WINHTTP ABI
extern void* WinHttpOpen(const WCHAR* agent, DWORD access, const WCHAR* proxy, const WCHAR* bypass, DWORD flags);
extern void* WinHttpConnect(void* session, const WCHAR* server, uint16_t port, DWORD reserved);
extern void* WinHttpOpenRequest(void* connection, const WCHAR* method, const WCHAR* object, const WCHAR* version, const WCHAR* referrer, const WCHAR** accept_types, DWORD flags);
extern BOOL WinHttpSetTimeouts(void* handle, int resolve, int connect, int send, int receive);
extern BOOL WinHttpSetOption(void* handle, DWORD option, void* buffer, DWORD size);
extern BOOL WinHttpAddRequestHeaders(void* request, const WCHAR* headers, DWORD length, DWORD modifiers);
extern BOOL WinHttpSendRequest(void* request, const WCHAR* headers, DWORD header_length, void* data, DWORD data_length, DWORD total_length, uintptr_t context);
extern BOOL WinHttpReceiveResponse(void* request, void* reserved);
extern BOOL WinHttpQueryHeaders(void* request, DWORD level, const WCHAR* name, void* buffer, DWORD* length, DWORD* index);
extern BOOL WinHttpReadData(void* request, void* buffer, DWORD length, DWORD* read);
extern BOOL WinHttpCloseHandle(void* handle);
extern void(*WinHttpSetStatusCallback(void* handle, void(*callback)(void*, uintptr_t, DWORD, void*, DWORD), DWORD notifications, uintptr_t reserved))(void*, uintptr_t, DWORD, void*, DWORD);
extern HANDLE CreateEventW(void* attributes, BOOL manual_reset, BOOL initial_state, const WCHAR* name);
extern BOOL SetEvent(HANDLE event);
// END HTTP WINHTTP ABI

// BEGIN HTTP WINHTTP CONSTANTS
static enum : unsigned {
	WinHttpNoProxy = 1,
	WinHttpEscapeDisable = 0x40,
	WinHttpEscapeDisableQuery = 0x80,
	WinHttpSecure = 0x00800000,
	WinHttpDisableFeature = 63,
	WinHttpContextValue = 45,
	WinHttpMaxHeader = 91,
	WinHttpDisableAll = 7,
	WinHttpRawHeaders = 22,
	WinHttpStatusCode = 0x20000013,
	WinHttpAddHeader = 0x20000000,
	WinHttpBadBuffer = 122,
	WinHttpUtf8 = 65001,
	WinHttpUtf8Strict = 8,
	WinHttpUtf16Strict = 0x80,
	WinHttpHandleClosing = 0x800,
	WinHttpHandleNotifications = 0x0c00
};
// END HTTP WINHTTP CONSTANTS

static struct HttpWinContext {
	HANDLE closed;
};

static void http_win_callback(void* handle, uintptr_t context, DWORD status, void* information, DWORD length) {
	(void)handle;
	(void)information;
	(void)length;
	HttpWinContext* state = (HttpWinContext*)context;
	if (state == NULL) {
		return;
	}
	if (status == WinHttpHandleClosing) {
		SetEvent(state.closed);
	}
}

static HttpError http_win_error(unsigned code) {
	int category = HttpTransport;
	if (code == 8 || code == 14) {
		category = HttpMemory;
	} else if (code == 12002) {
		category = HttpTimeout;
	} else if (code == 12181 || code == 12182) {
		category = HttpLimit;
	} else if (code == 12037 || code == 12038 || code == 12044 || code == 12045 || code == 12057 || code == 12170 || code == 12175 || code == 12179 || code == 12188) {
		category = HttpTls;
	}
	return http_error(category, (int)code, "WinHTTP operation failed");
}

static(WCHAR*, int) http_wide([[region]] Pool* p, const char[..] text) {
	if (len(text) > 2147483647u) {
		return (NULL, HttpInvalid);
	}
	int count = 0;
	if (len(text) != 0) {
		count = MultiByteToWideChar(WinHttpUtf8, WinHttpUtf8Strict, ptr(text), (int)len(text), NULL, 0);
		if (count <= 0) {
			return (NULL, HttpInvalid);
		}
	}
	WCHAR[..] wide = p.alloc(WCHAR, (size_t)count + 1);
	if (ptr(wide) == NULL) {
		return (NULL, HttpMemory);
	}
	if (count != 0 && MultiByteToWideChar(WinHttpUtf8, WinHttpUtf8Strict, ptr(text), (int)len(text), ptr(wide), count) != count) {
		return (NULL, HttpInvalid);
	}
	wide[(size_t)count] = 0;
	return (ptr(wide), HttpOk);
}

// Create a reusable direct-connection WinHTTP session.
[[provides]] (HttpClient, HttpError) http_client_open(HttpOptions options) {
	HttpClient client = { 0 };
	if (options.connect_timeout_ms <= 0 || options.io_timeout_ms <= 0 || options.max_headers == 0 || options.max_redirects < 0) {
		return (client, http_error(HttpInvalid, 0, "invalid HTTP client options"));
	}
	HttpState* state = (HttpState*)malloc(sizeof(HttpState));
	if (state == NULL) {
		return (client, http_error(HttpMemory, 0, "out of memory"));
	}
	state.backend = WinHttpOpen(NULL, WinHttpNoProxy, NULL, NULL, 0);
	if (state.backend == NULL) {
		unsigned error = GetLastError();
		free(state);
		return (client, http_win_error(error));
	}
	if (!WinHttpSetTimeouts(state.backend, options.connect_timeout_ms, options.connect_timeout_ms, options.io_timeout_ms, options.io_timeout_ms)) {
		unsigned error = GetLastError();
		WinHttpCloseHandle(state.backend);
		free(state);
		return (client, http_win_error(error));
	}
	state.options = options;
	client.native = state;
	return (client, http_error(HttpOk, 0, ""));
}

void ([[releases]] HttpClient* client).close() {
	if (client.native == NULL) {
		return;
	}
	HttpState* state = (HttpState*)client.native;
	WinHttpCloseHandle(state.backend);
	free(state);
	client.native = NULL;
}

static HttpError http_win_headers(Pool* p, void* request, const HttpHeader[..] headers, bool forward, bool drop_entity) {
	if (!forward) {
		return http_error(HttpOk, 0, "");
	}
	for (size_t i = 0; i < len(headers); i++) {
		const HttpHeader* h = &headers[i];
		if (drop_entity && len(h.name) >= 8 && http_name_equal(h.name[0 .. 8], "content-")) {
			continue;
		}
		char[..] line = { 0 };
		if (!p.copy(&line, h.name) || !p.append(&line, ": ") || !p.append(&line, h.value)) {
			return http_error(HttpMemory, 0, "out of memory");
		}
		auto (wide, err) = http_wide(p, line);
		if (err != HttpOk) {
			return http_error(err, 0, "invalid header encoding or out of memory");
		}
		if (!WinHttpAddRequestHeaders(request, wide, 0xffffffffu, WinHttpAddHeader)) {
			return http_win_error(GetLastError());
		}
	}
	return http_error(HttpOk, 0, "");
}

static HttpError http_win_read(Pool* p, void* request, HttpState* state, HttpExchange* exchange) {
	DWORD status = 0;
	DWORD size = sizeof(status);
	if (!WinHttpQueryHeaders(request, WinHttpStatusCode, NULL, &status, &size, NULL)) {
		return http_win_error(GetLastError());
	}
	exchange.status = (int)status;
	size = 0;
	if (WinHttpQueryHeaders(request, WinHttpRawHeaders, NULL, NULL, &size, NULL) || GetLastError() != WinHttpBadBuffer || size < 2 || (size & 1) != 0) {
		return http_error(HttpTransport, (int)GetLastError(), "cannot obtain WinHTTP response headers");
	}
	if (size / 2 > 2147483647u) {
		return http_error(HttpLimit, 0, "response headers too large");
	}
	WCHAR[..] wide = p.alloc(WCHAR, size / 2);
	if (ptr(wide) == NULL) {
		return http_error(HttpMemory, 0, "out of memory");
	}
	if (!WinHttpQueryHeaders(request, WinHttpRawHeaders, NULL, ptr(wide), &size, NULL)) {
		return http_win_error(GetLastError());
	}
	if ((size & 1) != 0 || size / 2 > 2147483647u) {
		return http_error(HttpTransport, 0, "invalid WinHTTP response header size");
	}
	int chars = (int)(size / 2);
	int bytes = WideCharToMultiByte(WinHttpUtf8, WinHttpUtf16Strict, ptr(wide), chars, NULL, 0, NULL, NULL);
	if (bytes <= 0) {
		return http_error(HttpTransport, (int)GetLastError(), "invalid WinHTTP response headers");
	}
	if (!reserve(&exchange.headers, (size_t)bytes)) {
		return http_error(HttpMemory, 0, "out of memory");
	}
	if (WideCharToMultiByte(WinHttpUtf8, WinHttpUtf16Strict, ptr(wide), chars, ptr(exchange.headers), bytes, NULL, NULL) != bytes) {
		return http_error(HttpTransport, (int)GetLastError(), "invalid WinHTTP response headers");
	}
	exchange.headers = ranged(exchange.headers, (size_t)bytes, cap(exchange.headers));
	for (;;) {
		char buf[8192] = { 0 };
		DWORD n = 0;
		if (!WinHttpReadData(request, buf, sizeof(buf), &n)) {
			return http_win_error(GetLastError());
		}
		if (n == 0) {
			break;
		}
		if ((size_t)n > state.options.max_body - len(exchange.body)) {
			return http_error(HttpLimit, 0, "response body limit exceeded");
		}
		if (!append(&exchange.body, ranged(buf, n))) {
			return http_error(HttpMemory, 0, "out of memory");
		}
	}
	return http_error(HttpOk, 0, "");
}

static HttpError http_backend_exchange(HttpState* state, const char[..] method, const char[..] url, const HttpHeader[..] headers, const uint8_t[..] body, bool forward_headers, bool drop_entity, HttpExchange* exchange) {
	if (len(body) > 0xffffffffu) {
		return http_error(HttpInvalid, 0, "request body exceeds WinHTTP limit");
	}
	auto (parsed, parse_err) = url_parse(url);
	if (parse_err != UrlOk) {
		return http_error(HttpInvalid, 0, "invalid URL");
	}
	pool scratch {
		const char[..] host = url[parsed.host_start .. parsed.host_end];
		if (len(host) > 0 && host[0] == '[') {
			host = host[1 .. len(host)-1];
		}
		auto (whost, host_error) = http_wide(&scratch, host);
		auto (wmethod, method_error) = http_wide(&scratch, method);
		char[..] object = { 0 };
		if (parsed.authority_end == parsed.end || url[parsed.authority_end] == '?') {
			if (!scratch.copy(&object, "/")) {
				return http_error(HttpMemory, 0, "out of memory");
			}
		}
		if (!scratch.append(&object, url[parsed.authority_end .. parsed.end])) {
			return http_error(HttpMemory, 0, "out of memory");
		}
		auto (wobject, object_error) = http_wide(&scratch, object);
		if (host_error != HttpOk || method_error != HttpOk || object_error != HttpOk) {
			int error = HttpInvalid;
			if (host_error == HttpMemory || method_error == HttpMemory || object_error == HttpMemory) {
				error = HttpMemory;
			}
			return http_error(error, 0, "invalid URL encoding or out of memory");
		}
		void* connection = WinHttpConnect(state.backend, whost, (uint16_t)parsed.port, 0);
		if (connection == NULL) {
			return http_win_error(GetLastError());
		}
		unsigned flags = WinHttpEscapeDisable | WinHttpEscapeDisableQuery;
		if (parsed.secure) {
			flags |= WinHttpSecure;
		}
		void* request = WinHttpOpenRequest(connection, wmethod, wobject, NULL, NULL, NULL, flags);
		if (request == NULL) {
			unsigned error = GetLastError();
			WinHttpCloseHandle(connection);
			return http_win_error(error);
		}
		unsigned disable = WinHttpDisableAll;
		size_t remaining = state.options.max_headers;
		if (remaining < 65536) {
			remaining = 65536;
		}
		unsigned max_header = 0xffffffffu;
		if (remaining < (size_t)max_header) {
			max_header = (unsigned)remaining;
		}
		if (!WinHttpSetOption(request, WinHttpDisableFeature, &disable, sizeof(disable)) || !WinHttpSetOption(request, WinHttpMaxHeader, &max_header, sizeof(max_header))) {
			unsigned error = GetLastError();
			WinHttpCloseHandle(request);
			WinHttpCloseHandle(connection);
			return http_win_error(error);
		}
		HttpWinContext* context = (HttpWinContext*)malloc(sizeof(HttpWinContext));
		if (context == NULL) {
			WinHttpCloseHandle(request);
			WinHttpCloseHandle(connection);
			return http_error(HttpMemory, 0, "out of memory");
		}
		context.closed = CreateEventW(NULL, 1, 0, NULL);
		if (context.closed == NULL) {
			unsigned error = GetLastError();
			free(context);
			WinHttpCloseHandle(request);
			WinHttpCloseHandle(connection);
			return http_win_error(error);
		}
		uintptr_t context_value = (uintptr_t)context;
		if (!WinHttpSetOption(request, WinHttpContextValue, &context_value, sizeof(context_value))) {
			unsigned error = GetLastError();
			CloseHandle(context.closed);
			free(context);
			WinHttpCloseHandle(request);
			WinHttpCloseHandle(connection);
			return http_win_error(error);
		}
		void(*previous)(void*, uintptr_t, DWORD, void*, DWORD) = WinHttpSetStatusCallback(request, http_win_callback, WinHttpHandleNotifications, 0);
		if ((intptr_t)previous == -1) {
			unsigned error = GetLastError();
			CloseHandle(context.closed);
			free(context);
			WinHttpCloseHandle(request);
			WinHttpCloseHandle(connection);
			return http_win_error(error);
		}
		HttpError result = http_win_headers(&scratch, request, headers, forward_headers, drop_entity);
		void* payload = NULL;
		if (result.code == HttpOk && len(body) != 0) {
			payload = malloc(len(body));
			if (payload == NULL) {
				result = http_error(HttpMemory, 0, "out of memory");
			} else {
				memcpy(payload, ptr(body), len(body));
			}
		}
		if (result.code == HttpOk && !WinHttpSendRequest(request, NULL, 0, payload, (DWORD)len(body), (DWORD)len(body), context_value)) {
			result = http_win_error(GetLastError());
		}
		if (result.code == HttpOk && !WinHttpReceiveResponse(request, NULL)) {
			result = http_win_error(GetLastError());
		}
		if (result.code == HttpOk) {
			result = http_win_read(&scratch, request, state, exchange);
		}
		WinHttpCloseHandle(request);
		WinHttpCloseHandle(connection);
		DWORD wait_result = WaitForSingleObject(context.closed, 5000);
		if (wait_result != 0) {
			// ponytail: retain the callback context and payload if WinHTTP
			// fails to signal closure, avoiding a possible use-after-free.
			int native_error = wait_result == 0xffffffffu ? (int)GetLastError() : 0;
			return http_error(HttpTransport, native_error, "WinHTTP callback did not close");
		}
		free(payload);
		CloseHandle(context.closed);
		free(context);
		return result;
	}
}
#endif
