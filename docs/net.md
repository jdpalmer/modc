# net

TCP listen / accept / dial shaped like Go’s `net` package. Connection streams
are owned [`fs.File`](os.md) handles (`read` / `write` / `close`, and
`Poll.add_file` on POSIX).

```c
import "net";
import "fs";
```

## API

```c
struct Listener { static void *native; };  /* zero = closed */

[[provides]] (Listener, bool) net_listen(const char[..] network, const char[..] address);
(char[..], bool) (Listener *ln).addr([[region]] Pool *p);  /* bound "host:port" */
[[provides]] (File, bool) (Listener *ln).accept();
void ([[releases]] Listener *ln).close();

[[provides]] (File, bool) net_dial(const char[..] network, const char[..] address);
```

**Networks (v1):** `"tcp"`, `"tcp4"`, `"tcp6"`.

**Addresses:** Go-style `"127.0.0.1:0"`, `":8080"`, `"[::1]:0"`. Port `0` is
ephemeral — call `.addr()` after listen for the bound `host:port` string (minted
into the pool). Empty host on listen binds any; empty host on dial means
loopback.

**No DNS:** the host must be empty or a numeric IP. Hostnames fail.

**Not in this cut:** Unix domain sockets, named pipes, UDP, HTTP.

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

On Win32, accepted/dialed sockets use `file_from_winsock` internally
(`closesocket` + `recv`/`send`). POSIX uses `file_from_fd`.
