#ifndef _WIN32
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#pragma modc c_libs(":libcurl.so.4", ":libpthread.so.0")
#else
#pragma modc c_libs(curl)
#endif

// The ABI check extracts this block to compare it with native headers.
// BEGIN HTTP CURL ABI
static struct ModcCurlList {
	char* data;
	struct ModcCurlList* next;
};
static struct ModcCurlVersion {
	int age;
	const char* version;
	unsigned version_num;
	const char* host;
	int features;
};

#ifdef __APPLE__
static struct ModcHttpOnce {
	int64_t signature;
	char opaque[8];
};
#define MODC_HTTP_ONCE struct ModcHttpOnce
#else
#define MODC_HTTP_ONCE int
#endif

extern int pthread_once(MODC_HTTP_ONCE* once, void(*init)());
extern int curl_global_init(int64_t flags);
extern void curl_global_cleanup();
extern struct ModcCurlVersion* curl_version_info(int age);
extern void* curl_easy_init();
extern void curl_easy_cleanup(void* handle);
extern void curl_easy_reset(void* handle);
extern int curl_easy_setopt(void* handle, int option, ...);
extern int curl_easy_getinfo(void* handle, int info, ...);
extern int curl_easy_perform(void* handle);
extern const char* curl_easy_strerror(int code);
extern struct ModcCurlList* curl_slist_append(struct ModcCurlList* list, const char* line);
extern void curl_slist_free_all(struct ModcCurlList* list);
// END HTTP CURL ABI

#ifdef __APPLE__
static MODC_HTTP_ONCE http_curl_once = {
	0x30b1bcba,
	{ 0 }
};
#else
static MODC_HTTP_ONCE http_curl_once = 0;
#endif
static int http_curl_init_result = -1;

// BEGIN HTTP CURL CONSTANTS
static enum {
	CurlWriteData = 10001,
	CurlUrl = 10002,
	CurlProxy = 10004,
	CurlWriteFunction = 20011,
	CurlPostFields = 10015,
	CurlLowSpeedLimit = 19,
	CurlLowSpeedTime = 20,
	CurlHeaders = 10023,
	CurlHeaderData = 10029,
	CurlCustomRequest = 10036,
	CurlNoBody = 44,
	CurlNetrc = 51,
	CurlFollow = 52,
	CurlVerifyPeer = 64,
	CurlHeaderFunction = 20079,
	CurlVerifyHost = 81,
	CurlNoSignal = 99,
	CurlPostFieldsSize = 30120,
	CurlConnectTimeout = 156,
	CurlContentDecoding = 158,
	CurlProtocols = 181,
	CurlResponseCode = 0x200002,
	CurlThreadSafe = 1 << 30
};
// END HTTP CURL CONSTANTS

static struct HttpCurlTransfer {
	HttpExchange* exchange;
	size_t max_header_block;
	size_t header_block;
	size_t max_body;
	int header_state;
	int error;
};

static size_t http_curl_body(char* data, size_t size, size_t count, void* context) {
	HttpCurlTransfer* transfer = (HttpCurlTransfer*)context;
	if (size != 0 && count > ~(size_t)0 / size) {
		transfer.error = HttpLimit;
		return 0;
	}
	size_t n = size * count;
	if (n > transfer.max_body - len(transfer.exchange.body)) {
		transfer.error = HttpLimit;
		return 0;
	}
	if (n != 0 && !append(&transfer.exchange.body, ranged(data, n))) {
		transfer.error = HttpMemory;
		return 0;
	}
	return n;
}

static size_t http_curl_header(char* data, size_t size, size_t count, void* context) {
	HttpCurlTransfer* transfer = (HttpCurlTransfer*)context;
	if (size != 0 && count > ~(size_t)0 / size) {
		transfer.error = HttpLimit;
		return 0;
	}
	size_t n = size * count;
	char[..] line = ranged(data, n);
	if (transfer.header_state == 3) {
		return n;
	}
	if (n > transfer.max_header_block - transfer.header_block) {
		transfer.error = HttpLimit;
		return 0;
	}
	transfer.header_block += n;
	if (transfer.header_state == 0) {
		if (n < 12 || memcmp(data, "HTTP/", 5) != 0) {
			transfer.error = HttpTransport;
			return 0;
		}
		size_t i = 5;
		while (i < n && line[i] != ' ') {
			i++;
		}
		while (i < n && line[i] == ' ') {
			i++;
		}
		if (n - i < 3 || line[i] < '0' || line[i] > '9' || line[i + 1] < '0' || line[i + 1] > '9' || line[i + 2] < '0' || line[i + 2] > '9') {
			transfer.error = HttpTransport;
			return 0;
		}
		int status = (line[i] - '0') * 100 + (line[i + 1] - '0') * 10 + line[i + 2] - '0';
		transfer.header_state = status >= 100 && status < 200 && status != 101 ? 1 : 2;
	}
	bool end = (n == 2 && line[0] == '\r' && line[1] == '\n') || (n == 1 && line[0] == '\n');
	if (transfer.header_state == 2 && n != 0 && !append(&transfer.exchange.headers, ranged(data, n))) {
		transfer.error = HttpMemory;
		return 0;
	}
	if (end) {
		transfer.header_state = transfer.header_state == 1 ? 0 : 3;
		transfer.header_block = 0;
	}
	return n;
}

static int http_curl_long(void* easy, int option, int64_t value) {
	return curl_easy_setopt(easy, option, value);
}

static int http_curl_ptr(void* easy, int option, const void* value) {
	return curl_easy_setopt(easy, option, value);
}

static int http_curl_callback(void* easy, int option, size_t(*value)(char*, size_t, size_t, void*)) {
	return curl_easy_setopt(easy, option, value);
}

static HttpError http_curl_error(int code) {
	int category = HttpTransport;
	if (code == 27) {
		category = HttpMemory;
	} else if (code == 28) {
		category = HttpTimeout;
	} else if (code == 35 || code == 51 || code == 58 || code == 60 || code == 77 || code == 80 || code == 82 || code == 83 || code == 90 || code == 91) {
		category = HttpTls;
	}
	const char* text = curl_easy_strerror(code);
	return http_error(category, code, ranged(text, strlen(text)));
}

static int http_curl_header_list([[region]] Pool* p, const HttpHeader[..] headers, bool forward_headers, bool drop_entity, struct ModcCurlList** out) {
	bool content_type = false;
	for (size_t i = 0; i < len(headers); i++) {
		const HttpHeader* h = &headers[i];
		if (!forward_headers || (drop_entity && len(h.name) >= 8 && http_name_equal(h.name[0 .. 8], "content-"))) {
			continue;
		}
		if (http_name_equal(h.name, "Content-Type")) {
			content_type = true;
		}
		char[..] line = { 0 };
		if (!p.copy(&line, h.name) || !p.append(&line, len(h.value) == 0 ? ";" : ": ") || !p.append(&line, h.value)) {
			return HttpMemory;
		}
		char* z = p.cstr(line);
		if (z == NULL) {
			return HttpMemory;
		}
		struct ModcCurlList* next = curl_slist_append(*out, z);
		if (next == NULL) {
			return HttpMemory;
		}
		*out = next;
	}
	if (!content_type) {
		struct ModcCurlList* next = curl_slist_append(*out, "Content-Type:");
		if (next == NULL) {
			return HttpMemory;
		}
		*out = next;
	}
	return HttpOk;
}

static HttpError http_backend_exchange(HttpState* state, const char[..] method, const char[..] url, const HttpHeader[..] headers, const uint8_t[..] body, bool forward_headers, bool drop_entity, HttpExchange* exchange) {
	size_t block_limit = state.options.max_headers;
	if (block_limit < 65536) {
		block_limit = 65536;
	}
	HttpCurlTransfer transfer = {
		exchange,
		block_limit,
		0,
		state.options.max_body,
		0,
		HttpOk
	};
	struct ModcCurlList* list = NULL;
	int code = 0;
	pool scratch {
		int hrc = http_curl_header_list(&scratch, headers, forward_headers, drop_entity, &list);
		char* zurl = scratch.cstr(url);
		char* zmethod = scratch.cstr(method);
		if (hrc != HttpOk || zurl == NULL || zmethod == NULL) {
			curl_slist_free_all(list);
			return http_error(HttpMemory, 0, "out of memory");
		}
		void* easy = state.backend;
		curl_easy_reset(easy);
		int setup = http_curl_ptr(easy, CurlUrl, zurl);
		int64_t seconds = state.options.io_timeout_ms / 1000;
		if (state.options.io_timeout_ms % 1000 != 0) {
			seconds++;
		}
		if (setup != 0 || (setup = http_curl_ptr(easy, CurlProxy, "")) != 0 || (setup = http_curl_ptr(easy, CurlCustomRequest, zmethod)) != 0 || (setup = http_curl_long(easy, CurlFollow, 0)) != 0 || (setup = http_curl_long(easy, CurlNoSignal, 1)) != 0 || (setup = http_curl_long(easy, CurlNetrc, 0)) != 0 || (setup = http_curl_long(easy, CurlVerifyPeer, 1)) != 0 || (setup = http_curl_long(easy, CurlVerifyHost, 2)) != 0 || (setup = http_curl_long(easy, CurlProtocols, 3)) != 0 || (setup = http_curl_long(easy, CurlContentDecoding, 0)) != 0 || (setup = http_curl_long(easy, CurlConnectTimeout, state.options.connect_timeout_ms)) != 0 || (setup = http_curl_long(easy, CurlLowSpeedLimit, 1)) != 0 || (setup = http_curl_long(easy, CurlLowSpeedTime, seconds)) != 0 || (setup = http_curl_ptr(easy, CurlWriteData, &transfer)) != 0 || (setup = http_curl_ptr(easy, CurlHeaderData, &transfer)) != 0 || (setup = http_curl_callback(easy, CurlWriteFunction, http_curl_body)) != 0 || (setup = http_curl_callback(easy, CurlHeaderFunction, http_curl_header)) != 0 || (setup = http_curl_ptr(easy, CurlHeaders, list)) != 0) {
			curl_easy_reset(easy);
			curl_slist_free_all(list);
			return http_curl_error(setup);
		}
		if (http_equal(method, "HEAD")) {
			setup = http_curl_long(easy, CurlNoBody, 1);
		} else if (len(body) != 0 || !http_equal(method, "GET")) {
			const void* data = "";
			if (len(body) != 0) {
				data = ptr(body);
			}
			setup = http_curl_ptr(easy, CurlPostFields, data);
			if (setup == 0) {
				int64_t body_len = (int64_t)len(body);
				setup = curl_easy_setopt(easy, CurlPostFieldsSize, body_len);
			}
		}
		if (setup == 0) {
			code = curl_easy_perform(easy);
			if (code == 0) {
				int64_t status = 0;
				code = curl_easy_getinfo(easy, CurlResponseCode, &status);
				if (code == 0) {
					exchange.status = (int)status;
				}
			}
		}
		curl_easy_reset(easy);
		curl_slist_free_all(list);
		if (transfer.error == HttpLimit) {
			return http_error(HttpLimit, code, "response limit exceeded");
		}
		if (transfer.error == HttpMemory) {
			return http_error(HttpMemory, code, "out of memory");
		}
		if (transfer.error == HttpTransport) {
			return http_error(HttpTransport, code, "invalid response status line");
		}
		if (setup != 0) {
			return http_curl_error(setup);
		}
		if (code != 0) {
			return http_curl_error(code);
		}
		return http_error(HttpOk, 0, "");
	}
}

static void http_curl_init_once() {
	int rc = curl_global_init(3);
	if (rc != 0) {
		http_curl_init_result = rc;
		return;
	}
	struct ModcCurlVersion* info = curl_version_info(0);
	if (info == NULL || info.version_num < 0x075400u || (info.features & CurlThreadSafe) == 0) {
		curl_global_cleanup();
		http_curl_init_result = -1;
		return;
	}
	http_curl_init_result = 0;
}

// Create a reusable client. Call close on a successful result.
[[provides]] (HttpClient, HttpError) http_client_open(HttpOptions options) {
	HttpClient client = { 0 };
	if (options.connect_timeout_ms <= 0 || options.io_timeout_ms <= 0 || options.max_headers == 0 || options.max_redirects < 0) {
		return (client, http_error(HttpInvalid, 0, "invalid HTTP client options"));
	}
	int once = pthread_once(&http_curl_once, http_curl_init_once);
	if (once != 0 || http_curl_init_result != 0) {
		return (client, http_error(HttpTransport, once != 0 ? once : http_curl_init_result, "libcurl initialization failed or libcurl is too old"));
	}
	HttpState* state = (HttpState*)malloc(sizeof(HttpState));
	if (state == NULL) {
		return (client, http_error(HttpMemory, 0, "out of memory"));
	}
	state.backend = curl_easy_init();
	if (state.backend == NULL) {
		free(state);
		return (client, http_error(HttpMemory, 0, "curl_easy_init failed"));
	}
	state.options = options;
	client.native = state;
	return (client, http_error(HttpOk, 0, ""));
}

// Close an open client. Closing a zero-initialized client is harmless.
void ([[releases]] HttpClient* client).close() {
	if (client.native == NULL) {
		return;
	}
	HttpState* state = (HttpState*)client.native;
	curl_easy_cleanup(state.backend);
	free(state);
	client.native = NULL;
}
#endif
