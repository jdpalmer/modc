# url

The `url` package parses absolute `http://` and `https://` URLs, normalizes
dot segments, resolves relative references, and percent-encodes or decodes
bytes. It is intentionally smaller than a full WHATWG URL implementation:
no userinfo, no arbitrary schemes, and fragments are dropped on resolve.

```c
#include <url>

pool p {
    auto (parsed, err) = url_parse("https://Example.com:443/a/b?x=1#frag");
    if (err != UrlOk) {
        return 1;
    }
    // parsed.host(...), .path(...), .query(...), .port, .secure
    auto (abs, resolve_err) = url_resolve(&p, "https://a/b/c", "../d");
    auto (enc, enc_err) = url_encode(&p, "a b");
}
```

## Parse

`url_parse` returns offsets into the caller's text plus `port` and `secure`.
`.scheme` / `.host` / `.path` / `.query` take that same text and return views
into it — they must not outlive the string. Host matching for
`url_same_origin` is ASCII case-insensitive. Default ports are 80 and 443.

## Resolve / normalize

`url_normalize` removes `.` / `..` path segments without collapsing repeated
slashes. `url_resolve` joins a base URL and a reference (RFC 3986 subset) and
normalizes; `#fragment` is discarded. Both mint into the caller `Pool*`; the
result dies with that pool (or `p.reset` / `p.free`).

## Query helpers

`url_query_get(query, key)` reads the first `key=` value from a query string
**without** a leading `?`. The value is a view into `query`. Values are not
decoded—call `url_decode` if needed. `url_encode` / `url_decode` percent-code
non-unreserved bytes (`+` is not special) and mint into the caller pool.

## Errors

`UrlOk`, `UrlInvalid`, `UrlMemory`. Codes align with the HTTP client's
`HttpOk` / `HttpInvalid` / `HttpMemory` so transports can forward them.
