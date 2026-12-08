#include <assert.h>
#include <string.h>
#include <url>
#include <str>

static void check_resolve(const char[..] base, const char[..] ref, const char[..] expected) {
	pool p {
		auto (actual, error) = url_resolve(&p, base, ref);
		assert(error == UrlOk);
		assert(actual.eq(expected));
	}
}

int main() {
	const char[..] base = "http://a/b/c/d;p?q";
	check_resolve(base, "g", "http://a/b/c/g");
	check_resolve(base, "./g", "http://a/b/c/g");
	check_resolve(base, "../g", "http://a/b/g");
	check_resolve(base, ".", "http://a/b/c/");
	check_resolve(base, "..", "http://a/b/");
	check_resolve(base, "./", "http://a/b/c/");
	check_resolve(base, "../", "http://a/b/");
	check_resolve(base, "../../g", "http://a/g");
	check_resolve(base, "../../../g", "http://a/g");
	check_resolve(base, "g/./h", "http://a/b/c/g/h");
	check_resolve(base, "g/../h", "http://a/b/c/h");
	check_resolve(base, "g?y/../x", "http://a/b/c/g?y/../x");
	check_resolve(base, "g#s/../x", "http://a/b/c/g");
	check_resolve(base, "/g", "http://a/g");
	check_resolve(base, "//other/x", "http://other/x");
	check_resolve(base, "?y", "http://a/b/c/d;p?y");
	check_resolve(base, "#frag", "http://a/b/c/d;p?q");
	check_resolve(base, "", "http://a/b/c/d;p?q");
	check_resolve(base, "g?y#frag", "http://a/b/c/g?y");
	check_resolve(base, "/a//b/../c", "http://a/a//c");
	check_resolve(base, "/a/.", "http://a/a/");
	check_resolve(base, "/a/..", "http://a/");
	check_resolve("https://a", "child", "https://a/child");

	auto (a, aerr) = url_parse("HTTPS://EXAMPLE.com/a");
	auto (b, berr) = url_parse("https://example.COM:443/b");
	assert(aerr == UrlOk && berr == UrlOk);
	assert(url_same_origin("HTTPS://EXAMPLE.com/a", &a, "https://example.COM:443/b", &b));
	assert(a.scheme("HTTPS://EXAMPLE.com/a").eq("HTTPS"));
	assert(a.host("HTTPS://EXAMPLE.com/a").eq("EXAMPLE.com"));
	assert(a.path("HTTPS://EXAMPLE.com/a").eq("/a"));

	auto (b2, b2err) = url_parse("https://example.com:444/b");
	assert(b2err == UrlOk);
	assert(!url_same_origin("HTTPS://EXAMPLE.com/a", &a, "https://example.com:444/b", &b2));

	auto (v6a, v6ae) = url_parse("http://[::1]:80/a");
	auto (v6b, v6be) = url_parse("http://[::1]/b");
	assert(v6ae == UrlOk && v6be == UrlOk);
	assert(url_same_origin("http://[::1]:80/a", &v6a, "http://[::1]/b", &v6b));

	auto (_, bad_user) = url_parse("http://user@example.com/");
	assert(bad_user == UrlInvalid);
	auto (_, bad_port) = url_parse("http://example.com:65536/");
	assert(bad_port == UrlInvalid);
	auto (_, bad_ctrl) = url_parse("http://example.com/\r\n");
	assert(bad_ctrl == UrlInvalid);
	auto (_, bad_pct) = url_parse("http://example.com/%xx");
	assert(bad_pct == UrlInvalid);

	pool p {
		auto (bad, err) = url_resolve(&p, base, "file:///etc/passwd");
		assert(err == UrlInvalid && len(bad) == 0);

		auto (enc, eerr) = url_encode(&p, "a b/c");
		assert(eerr == UrlOk && enc.eq("a%20b%2Fc"));
		auto (dec, derr) = url_decode(&p, "a%20b%2Fc");
		assert(derr == UrlOk && dec.eq("a b/c"));

		auto (qurl, qerr) = url_parse("http://h/p?x=1&y=2&x=3");
		assert(qerr == UrlOk);
		auto (qv, found) = url_query_get(qurl.query("http://h/p?x=1&y=2&x=3"), "x");
		assert(found && qv.eq("1"));
		auto (yv, yfound) = url_query_get(qurl.query("http://h/p?x=1&y=2&x=3"), "y");
		assert(yfound && yv.eq("2"));
		auto (_, missing) = url_query_get(qurl.query("http://h/p?x=1&y=2&x=3"), "z");
		assert(!missing);

		char long_ref[6000] = {
			0
		};
		for (size_t i = 0; i < sizeof(long_ref); i++) {
			long_ref[i] = 'x';
		}
		auto (long_url, lerr) = url_resolve(&p, "https://a/b/", ranged(long_ref, sizeof(long_ref)));
		assert(lerr == UrlOk && len(long_url) == sizeof(long_ref) + 12);
		assert(memcmp(ptr(long_url), "https://a/b/", 12) == 0);
		assert(long_url[len(long_url) - 1] == 'x');
	}
	return 0;
}
