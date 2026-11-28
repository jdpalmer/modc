# net

Listen / accept / dial shaped like Go’s `net` package. Connection streams are
owned [`fs.File`](os.md) handles (`read` / `write` / `close`, and `Poll.add_file`
on POSIX and on Win32 for TCP sockets / named pipes).

```c
import "net";
import "fs";
```

## API

```c
struct Listener { static void *native; };  /* zero = closed */

[[provides]] (Listener, bool) net_listen(const char[..] network, const char[..] address);
(char[..], bool) (Listener *ln).addr([[region]] Pool *p);  /* bound address string */
[[provides]] (File, bool) (Listener *ln).accept();
void ([[releases]] Listener *ln).close();

[[provides]] (File, bool) net_dial(const char[..] network, const char[..] address);
```

**Networks:** `"tcp"`, `"tcp4"`, `"tcp6"`, `"unix"` (POSIX filesystem path),
`"pipe"` (Win32 named pipe).

**TCP addresses:** Go-style `"127.0.0.1:0"`, `":8080"`, `"[::1]:0"`. Port `0` is
ephemeral — call `.addr()` after listen for the bound `host:port` string (minted
into the pool). Empty host on listen binds any; empty host on dial means
loopback. Host must be empty or a numeric IP (no DNS in this cut).

**Unix:** address is a filesystem path (e.g. under `os_runtime_dir`). `.addr()`
returns that path. Closing the listener unlinks the path.

**Pipe (Win32):** address is a short name (`modc-rpc`) or a full
`\\.\pipe\name`. `.addr()` returns the full `\\.\pipe\…` path. Closing the
listener closes the pending instance; connected clients stay open.

Cross-platform note: `"unix"` fails on Win32; `"pipe"` fails on POSIX.

**Not in this cut:** UDP, HTTP, DNS hostnames, accept/dial timeouts.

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
