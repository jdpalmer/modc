#include <assert.h>
#include <string.h>
import "utf8";
#include "../http/mod.mc"
#include "../http/url.mc"

static void check_url(const char[..] base, const char[..] ref, const char[..] expected) {
	pool p {
		auto (actual, error) = http_url_resolve(&p, base, ref);
		assert(error == HttpOk);
		assert(len(actual) == len(expected));
		assert(memcmp(ptr(actual), ptr(expected), len(expected)) == 0);
	}
}

int main() {
	const char[..] base = "http://a/b/c/d;p?q";
	check_url(base, "g", "http://a/b/c/g");
	check_url(base, "./g", "http://a/b/c/g");
	check_url(base, "../g", "http://a/b/g");
	check_url(base, ".", "http://a/b/c/");
	check_url(base, "..", "http://a/b/");
	check_url(base, "./", "http://a/b/c/");
	check_url(base, "../", "http://a/b/");
	check_url(base, "../../g", "http://a/g");
	check_url(base, "../../../g", "http://a/g");
	check_url(base, "g/./h", "http://a/b/c/g/h");
	check_url(base, "g/../h", "http://a/b/c/h");
	check_url(base, "g?y/../x", "http://a/b/c/g?y/../x");
	check_url(base, "g#s/../x", "http://a/b/c/g");
	check_url(base, "/g", "http://a/g");
	check_url(base, "//other/x", "http://other/x");
	check_url(base, "?y", "http://a/b/c/d;p?y");
	check_url(base, "#frag", "http://a/b/c/d;p?q");
	check_url(base, "", "http://a/b/c/d;p?q");
	check_url(base, "g?y#frag", "http://a/b/c/g?y");
	check_url(base, "/a//b/../c", "http://a/a//c");
	check_url(base, "/a/.", "http://a/a/");
	check_url(base, "/a/..", "http://a/");
	check_url("https://a", "child", "https://a/child");
	HttpUrl a = { 0 };
	HttpUrl b = { 0 };
	assert(http_url_parse("HTTPS://EXAMPLE.com/a", &a));
	assert(http_url_parse("https://example.COM:443/b", &b));
	assert(http_same_origin("HTTPS://EXAMPLE.com/a", &a, "https://example.COM:443/b", &b));
	assert(http_url_parse("https://example.com:444/b", &b));
	assert(!http_same_origin("HTTPS://EXAMPLE.com/a", &a, "https://example.com:444/b", &b));
	assert(http_url_parse("http://[::1]:80/a", &a));
	assert(http_url_parse("http://[::1]/b", &b));
	assert(http_same_origin("http://[::1]:80/a", &a, "http://[::1]/b", &b));
	assert(!http_url_parse("http://user@example.com/", &a));
	assert(!http_url_parse("http://example.com:65536/", &a));
	assert(!http_url_parse("http://example.com/\r\n", &a));
	assert(!http_url_parse("http://example.com/%xx", &a));
	pool p {
		auto (bad, err) = http_url_resolve(&p, base, "file:///etc/passwd");
		assert(err == HttpInvalid && len(bad) == 0);
	}
	char long_ref[6000] = { 0 };
	for (size_t i = 0; i < sizeof(long_ref); i++) {
		long_ref[i] = 'x';
	}
	pool p {
		auto (long_url, err) = http_url_resolve(&p, "https://a/b/", ranged(long_ref, sizeof(long_ref)));
		assert(err == HttpOk && len(long_url) == sizeof(long_ref)+12);
		assert(memcmp(ptr(long_url), "https://a/b/", 12) == 0);
		assert(long_url[len(long_url)-1] == 'x');
	}
	return 0;
}
