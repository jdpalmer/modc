# http

The `http` package provides a synchronous, buffered HTTP client. It is not a
full implementation of Go's `net/http`: there is no server, streaming, cookie
jar, proxy configuration, cancellation, or whole-request deadline. Absolute URL
parse/normalize/resolve for redirects comes from the [url](url.md) package.

**Status:** the Linux and Windows backends have been cross-built but not yet
runtime tested on those platforms; Windows is experimental. WinHTTP converts
response headers through UTF-16, so non-ASCII header bytes are not guaranteed
to match the libcurl backend. If WinHTTP does not confirm request-handle closure
within five seconds, the backend reports an error and retains the callback state
and request-body copy to avoid freeing memory that WinHTTP may still access.

```c
#include <http>

pool p {
    auto (response, error) = http_get(&p, "https://example.com/");
    if (error.code != HttpOk) {
        return 1;
    }
    // response.status, response.headers, and response.body
}
```

For repeated requests or custom methods, open a client and call `request`:

```c
#include <stdint.h>
#include <http>

auto (client, open_error) = http_client_open(http_options());
if (open_error.code != HttpOk) {
    return 1;
}
defer client.close();
pool p {
    HttpHeader headers[1] = { { "Content-Type", "application/octet-stream" } };
    uint8_t bytes[3] = { 1, 0, 2 };
    HttpRequest request = { 0 };
    request.method = "POST";
    request.url = "https://example.com/";
    request.headers = ranged(headers, 1);
    request.body = ranged(bytes, 3);
    auto (response, error) = client.request(&p, request);
    if (error.code != HttpOk) {
        return 1;
    }
}
```

Request views are borrowed until the blocking call returns. The caller must
keep their backing storage valid for the duration of the call. Response headers,
body, and per-call diagnostics belong to the supplied pool until it is reset or
freed. Diagnostic reporting may use a static fallback if allocation fails or
no pool was supplied. `http_client_open` diagnostics do not use a pool.
Clients are explicitly closed, may be reused, must not be copied while open,
and must not be used concurrently. A zero client can be closed safely.

`HttpError.code` is one of `HttpOk`, `HttpInvalid`, `HttpMemory`,
`HttpTransport`, `HttpTls`, `HttpTimeout`, or `HttpLimit`; `native_code` and
`message` supply backend diagnostics and may differ by platform. HTTP 4xx and
5xx statuses are successful exchanges, not transport errors. Response headers retain duplicates; use
`response.header("Name")` for the first case-insensitive match or iterate
`response.headers` for all of them. Trailers are not included.

`http_options()` defaults to a 10-second connect timeout, a 30-second I/O
timeout, an 8 MiB response body limit, a 64 KiB cumulative header limit, and
10 redirects. The header limit counts each final response header field across
redirects: the byte lengths of its decoded name and value plus four bytes per
field. Informational headers, status lines, and trailers do not count.
Backends also impose their own response-header safeguards and may reject a
response earlier. The limit does not bound total interim-header traffic or
native backend buffering, and is not a whole-request deadline.
Limits are configurable per client. On Unix, the I/O timeout
uses libcurl's low-speed timeout: it aborts when transfer speed stays below
one byte per second for the configured interval rounded up to seconds.
Windows uses WinHTTP resolve, connect, send, and receive timeouts. Neither is
an end-to-end deadline; DNS and individual operations can differ by backend.

Only HTTP and HTTPS URLs are accepted. Userinfo, non-ASCII hostnames,
malformed escapes and ports, and backslashes are rejected. Request methods and
header names must be HTTP tokens; request header values must be UTF-8 without
control characters other than tab. Caller-supplied `Content-Length` and
`Transfer-Encoding` are rejected. HEAD requests cannot have a body. Windows
limits a request body to 4,294,967,295 bytes.

Redirects are followed only for 301, 302, 303, 307 and 308 with a Location.
`max_redirects` is the number of hops that may be followed; `0` means return
the first redirect response without following. When the budget is exhausted,
the redirect response itself is returned rather than an `HttpLimit` error.
POST becomes GET for 301/302; 303 becomes GET except for HEAD; 307/308 retain
the method and buffered body. HTTPS-to-HTTP redirects are refused. All
caller-supplied headers are stripped permanently after an origin change.
Relative locations are resolved against the current URL. Redirect headers
count toward the cumulative limit.

Connections are direct and ignore ambient proxy settings. TLS certificate and
hostname verification remain enabled. Automatic authentication, cookies,
redirects, and content decoding are disabled. HTTP protocol versions and trust
stores depend on the platform backend.

macOS and Linux use libcurl 7.84.0 or newer with thread-safe global
initialization; Linux links the exact `libcurl.so.4` SONAME. Windows uses the
system WinHTTP DLL. Installing `modc` or building applications that do not
Including the `http` package does not require libcurl. HTTP applications do require the
appropriate backend library at link and run time.
