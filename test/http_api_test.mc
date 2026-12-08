#include <assert.h>
#include <stdint.h>
#include <http>

int main() {
	HttpOptions options = http_options();
	HttpHeader fields[2] = {
		{
			"Set-Cookie",
			"a=1"
		},
		{
			"set-cookie",
			"b=2"
		}
	};
	HttpResponse response = { 0 };
	response.headers = ranged(fields, 2);
	auto (value, found) = response.header("SET-cookie");
	assert(found);
	assert(len(value) == 3 && value[0] == 'a');
	auto (missing, exists) = response.header("other");
	assert(!exists && len(missing) == 0);
	auto (client, error) = http_client_open(options);
	assert(error.code == HttpOk);
	pool p {
		HttpRequest request = { 0 };
		request.url = "http://127.0.0.1/";
		request.method = "G ET";
		auto (unused_method, bad_method) = client.request(&p, request);
		assert(bad_method.code == HttpInvalid && len(unused_method.body) == 0);
		assert(len(bad_method.message) != 0);
		char first = bad_method.message[0];
		char[..] growth = p.alloc(char, 2 * 1024 * 1024);
		assert(len(growth) == 2 * 1024 * 1024 && bad_method.message[0] == first);
		request.method = "GET";
		request.url = "http://user@example.com/";
		auto (unused_url, bad_url) = client.request(&p, request);
		assert(bad_url.code == HttpInvalid && len(unused_url.headers) == 0);
		request.url = "http://127.0.0.1/";
		HttpHeader field[1] = { {
				"X-Test",
				"one\r\ntwo"
			} };
		request.headers = ranged(field, 1);
		auto (unused_header, bad_header) = client.request(&p, request);
		assert(bad_header.code == HttpInvalid && len(unused_header.headers) == 0);
		field[0].name = "Content-Length";
		field[0].value = "0";
		auto (unused_length, bad_length) = client.request(&p, request);
		assert(bad_length.code == HttpInvalid && len(unused_length.body) == 0);
		field[0].name = "Transfer-Encoding";
		auto (unused_encoding, bad_encoding) = client.request(&p, request);
		assert(bad_encoding.code == HttpInvalid && len(unused_encoding.body) == 0);
		request.headers = ranged((const HttpHeader*)0, 0);
		request.method = "HEAD";
		uint8_t byte[1] = { 1 };
		request.body = ranged(byte, 1);
		auto (unused_body, bad_body) = client.request(&p, request);
		assert(bad_body.code == HttpInvalid && len(unused_body.body) == 0);
	}
	client.close();
	pool p {
		HttpClient closed = { 0 };
		HttpRequest request = { 0 };
		request.url = "http://127.0.0.1/";
		request.method = "GET";
		auto (unused, closed_error) = closed.request(&p, request);
		assert(closed_error.code == HttpInvalid && len(unused.body) == 0);
	}
	options.connect_timeout_ms = 0;
	auto (invalid, bad) = http_client_open(options);
	assert(bad.code == HttpInvalid);
	invalid.close();
	return 0;
}
