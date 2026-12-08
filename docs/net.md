# net

Listen, accept, and dial modeled on Go's `net` package. Connection streams are
owned [`fs.File`](os.md) handles (`read` / `write` / `close`, and `Poll.add_file`
on POSIX and on Win32 for TCP sockets / named pipes). For the full list of generated signatures, run `modc doc net`.

```c
#include <net>
#include <fs>
```

## API

```c
struct Listener { static void* native; };  /* zero = closed */

[[provides]] (Listener, bool) net_listen(const char[..] network, const char[..] address);
(char[..], bool) (Listener* ln).addr([[region]] Pool* p);  /* bound address string */
[[provides]] (File, bool) (Listener* ln).accept();
[[provides]] (File, bool) (Listener* ln).accept_timeout(int64_t timeout_ms);
void ([[releases]] Listener* ln).close();

[[provides]] (File, bool) net_dial(const char[..] network, const char[..] address);
[[provides]] (File, bool) net_dial_timeout(const char[..] network, const char[..] address, int64_t timeout_ms);
```

`accept` / `net_dial` block. `accept_timeout` / `net_dial_timeout` take
`timeout_ms`: `< 0` blocks, `0` is non-blocking, `> 0` waits up to that many
milliseconds. Timeout returns `(zero, false)`.

**Networks:** `"tcp"`, `"tcp4"`, `"tcp6"`, `"unix"` (POSIX filesystem path),
`"pipe"` (Win32 named pipe).

**TCP addresses:** Go-style `"127.0.0.1:0"`, `":8080"`, `"[::1]:0"`, or
`"localhost:port"`. Port `0` is ephemeral; call `.addr()` after listen for the
bound `host:port` string (minted into the pool). Empty host on listen binds any;
empty host on dial means loopback. Dial resolves hostnames via `getaddrinfo`
(`"tcp"` = dual-stack try; `"tcp4"` / `"tcp6"` restrict family). Listen still
requires an empty or numeric host.

**Unix:** address is a filesystem path (e.g. under `os_runtime_dir`). `.addr()`
returns that path. Closing the listener unlinks the path.

**Pipe (Win32):** address is a short name (`modc-rpc`) or a full
`\\.\pipe\name`. `.addr()` returns the full `\\.\pipe\…` path. Closing the
listener closes the pending instance; connected clients stay open.

Cross-platform note: `"unix"` fails on Win32; `"pipe"` fails on POSIX.

**Not yet:** UDP. For buffered HTTP requests, see [http](http.md). For
standalone URL parse/resolve, see [url](url.md).

## Example

```c
auto (ln, ok) = net_listen("tcp", "127.0.0.1:0");
if (!ok) {
    return 1;
}
defer ln.close();
pool p {
    auto (addr, aok) = ln.addr(&p);
    auto (c, cok) = net_dial("tcp", addr);
    auto (s, sok) = ln.accept();
    /* c.write / s.read … */
    c.close();
    s.close();
}
```

On Win32, TCP sockets use `file_from_winsock` (`closesocket` + `recv`/`send`);
named-pipe connections use `file_from_handle`. POSIX uses `file_from_fd`.
