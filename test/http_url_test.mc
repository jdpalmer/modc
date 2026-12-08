/* http uses the public url package; resolve coverage lives in url_pkg_test. */
#include <assert.h>
#include <http>
#include <url>

int main() {
	pool p {
		HttpRequest request = {
			0
		};
		request.method = "GET";
		request.url = "http://user@example.com/";
		auto (client, open_error) = http_client_open(http_options());
		assert(open_error.code == HttpOk);
		defer client.close();
		auto (unused, bad) = client.request(&p, request);
		assert(bad.code == HttpInvalid && len(unused.body) == 0);
		auto (parsed, err) = url_parse("https://example.com/a");
		assert(err == UrlOk && parsed.secure && parsed.port == 443);
	}
	return 0;
}
