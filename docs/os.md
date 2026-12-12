# path, fs, os, and tty

These packages are a small standard library for paths, files, the process, and
terminals. They are neither POSIX nor Win32. Public code sees slash paths, `File`
handles, and multi-return results. There is no `errno` text yet.
For the full list of generated signatures, run `modc doc path`, `modc doc fs`, `modc doc os`, or `modc doc tty`.

**Ok-tuple order:** mint/I/O factories return `(T, bool)` (`path_join`,
`file_open`, `os_cwd`, `str_dup`, …). Lookups and searches that answer
“present?” return `(bool, T)` (`os_env`, `s.find`, `s.to_long`).

Native OS types stay behind a package-private `static void*`. Do not copy a
`File` by value (the same hazard as copying a `FILE*`). Pass `File*`, or call
methods on a local `File` the compiler addresses for you. Zero-init
`File f = {0}` is closed.

Import them like any other shipped package:

```c
#include <path>
#include <fs>
#include <os>
#include <tty>
```

## `path`

Logical paths always use `/`. `path_join` / `path_clean` mint into a caller
`Pool`. Host-bridge writers (`path_to_sys` / `path_from_sys`) fill a
caller buffer (`cap(dst)` is room) and return a view into that buffer. Path
readers are methods on `char[..]` (`p.is_abs()`, `p.dir()`, `p.base()`) and
return views into the input without allocating. `T[..]` is opaque: use
`len` / `cap` / `ptr`.

Buffer writers: on failure, if `cap(dst) > 0` the first byte is set to NUL and
no partial path is written. `cap(dst) == 0` is left unchanged. A successful
write stores the path bytes and, when one extra byte remains, a trailing NUL.
Pass `char[N]` or `ranged(p, 0, n)` for writable space.

- `bool (const char[..] p).is_abs()`: true if `p` starts with `/`. Drive letters are not absolute until `path_from_sys`.
- `const? char[..] (const? char[..] p).dir()`: view; `""` if none; `"/"` if root.
- `const? char[..] (const? char[..] p).base()`: view; trailing slashes ignored; `"/"` for root.
- `(char[..], bool) path_join(Pool* p, const char[..] a, const char[..] b)`: mint `a/b` into `p`, collapsing slashes at the boundary. An absolute `b` does not replace `a`; leading slashes on `b` are dropped. If `a` is empty and `b` started with `/`, the result stays absolute.
- `(char[..], bool) path_clean(Pool* p, const char[..] path)`: mint a cleaned path into `p` (`//`, `.`, and `..` collapsed). `..` does not climb above root or the start of a relative path.
- `(char[..], bool) path_to_sys(char[..] dst, const char[..] p)`: host form. Identity except on Win32, where `/` becomes `\` and a logical drive `/C:/…` becomes `C:\…`.
- `(char[..], bool) path_from_sys(char[..] dst, const char[..] sys)`: logical form. Identity except on Win32, where `\` becomes `/` and a host drive `C:\…` becomes `/C:/…` (so `p.is_abs()` is true).

No `stat`, `open`, or host separators in this package.

## `fs`

```c
struct File {
    static void* native;   /* package-private; NULL = closed */
};

enum : unsigned {
    OpenRead = 1,
    OpenWrite = 2,
    OpenCreate = 4,
    OpenAppend = 8,
    OpenTrunc = 16
};

enum { SeekSet = 0, SeekCur = 1, SeekEnd = 2 };

enum { KindFile = 1, KindDir = 2, KindOther = 3 };

struct FileInfo {
    int kind;           /* KindFile, KindDir, or KindOther */
    int64_t size;       /* bytes; 0 unless KindFile */
    int64_t mtime_ns;   /* wall-clock ns since Unix epoch; 0 if unknown */
};

struct Dir {
    static void* native;   /* package-private; NULL = closed */
};

enum { DefaultBufCap = 4096 };

struct Writer {
    static void* native;
};

struct Reader {
    static void* native;
};

([[provides]] File, bool) file_open(const char[..] path, unsigned flags);
([[provides]] File, bool) file_from_fd(int fd);        /* POSIX; takes ownership */
([[provides]] File, bool) file_from_fd_borrow(int fd); /* POSIX; close does not close fd */
([[provides]] File, bool) file_from_handle(void* h);   /* Win32; takes ownership */
([[provides]] File, bool) file_from_handle_borrow(void* h); /* Win32; close does not CloseHandle */
int file_fd(File* f);                              /* -1 if closed / non-POSIX */
void* file_handle(File* f);                        /* NULL if closed / non-Win32 */
(int64_t, bool) (File* f).read(char[..] dst);
(int64_t, bool) (File* f).write(const char[..] src);
(int64_t, bool) (File* f).seek(int64_t off, int whence);
void ([[releases]] File* f).close();

([[provides]] Writer, bool) writer_open(const char[..] path, unsigned flags, size_t cap);
([[provides]] Writer, bool) writer_from_file([[retains]] File* f, size_t cap);
(int64_t, bool) (Writer* w).write(const char[..] src);
bool (Writer* w).flush();
void ([[releases]] Writer* w).close();

([[provides]] Reader, bool) reader_open(const char[..] path, unsigned flags, size_t cap);
([[provides]] Reader, bool) reader_from_file([[retains]] File* f, size_t cap);
(int64_t, bool) (Reader* r).read(char[..] dst);
void ([[releases]] Reader* r).close();

(FileInfo, bool) fs_stat(const char[..] path);
([[provides]] Dir, bool) dir_open(const char[..] path);
(char[..], bool) (Dir* d).next();
void ([[releases]] Dir* d).close();

bool fs_remove(const char[..] path);          /* file or empty directory */
bool fs_rename(const char[..] from, const char[..] to);
bool fs_mkdir(const char[..] path);           /* one level; no mkdir -p */
(char[..], bool) fs_mkdir_temp(Pool* p, const char[..] dir, const char[..] pattern);
([[provides]] File, [[provides]] char[..], bool) fs_create_temp(Pool* p, const char[..] dir, const char[..] pattern);
(char[..], bool) fs_realpath(Pool* p, const char[..] path);
(char[..], bool) fs_readlink(Pool* p, const char[..] path);
```

Ownership attrs match the package iface: factories are `[[provides]]`,
teardown is `[[releases]]`, `writer_from_file` / `reader_from_file` are
`[[retains]]` on the borrowed `File*`. `Dir.next` returns a view into the
directory, with the lifetime described below.

An open file descriptor of 0 is stored in a heap blob, never as `native`
itself, so a closed handle stays NULL. `close` is idempotent on an
already-closed handle (`native == NULL`). Receivers follow the usual
live-handle rule in [methods.md](methods.md): do not call methods on a
null `File*` (the compiler inserts a null trap unless `--release`).

Result rules:

- `read`: `(n, true)` with `n > 0` is data (short reads are success); `(0, true)` is EOF; `(0, false)` is an error.
- `write`: `(n, true)` bytes written (short writes are allowed; callers loop); `(0, false)` is an error.
- `seek`: `(new_offset, true)` or `(0, false)` (pipes and other non-seekable files fail).
- Flags are an `unsigned` bitmask (`OpenRead | OpenWrite`). `OpenCreate` implies write. `OpenAppend` seeks to end before each write. `OpenTrunc` truncates on open when writing.
- `file_from_fd` / `file_from_handle` take ownership of an existing descriptor (`close` closes it). `file_from_fd_borrow` / `file_from_handle_borrow` wrap without ownership (`close` frees the blob only), used by `tty` for stdio. `file_from_winsock` (Win32) takes a `SOCKET` and uses `closesocket` / `recv` / `send` (used by [`net`](net.md)). `file_is_socket` is true for those Winsock files (always false on POSIX). There is no public `file_pipe`; `Cmd.pipe` creates pipes internally.

`Writer` / `Reader` buffer on top of `File`. `writer_open` / `reader_open`
own a new `File` (`close` flushes and closes it). `writer_from_file` /
`reader_from_file` borrow an existing `File` (`close` does not close the
`File`; the caller must). `cap == 0` uses `DefaultBufCap` (4096); other
values must be at least 4. Do not mix raw `File` I/O while a `Writer` /
`Reader` is live on that handle. `Poll` only sees the underlying `File`;
bytes still in the buffer are invisible to poll.

`Writer.flush` emits the longest complete UTF-8 prefix and retains a 1–3
byte incomplete trail across flushes. `close` does a flush-all (including any
trail) so data is not lost, then releases the buffer. Large writes flush
pending data then write through with the same trail-hold rule. On a `File`
error, unsent buffer contents are left best-effort unchanged. `Reader`
refills from `File` when empty; `(0, true)` is EOF when the file is at EOF
and the buffer is empty. There is no seek on `Writer` / `Reader` yet.

`fs_stat` follows symlinks. A missing path and a dangling symlink are both `!ok`, and the info is zeroed (`kind == 0`). There is no `fs_exists`. `KindOther` is anything that exists and is neither a regular file nor a directory. `size` is meaningful only for `KindFile`. `mtime_ns` is wall-clock time, not `os_mono_ns`.

`dir_open` fails if the path is not a directory. `next` returns a view into the handle, valid until the next `next` or `close`:

- non-empty and `true`: one component (`.` and `..` are skipped)
- empty and `true`: end of the directory
- empty and `false`: error

`Dir` follows the same handle rules as `File`. Do not copy it by value.

`fs_mkdir_temp` / `fs_create_temp` create a unique name under `dir` (empty `dir`
uses the same default root as `os_temp_dir`). A final `*` in `pattern` is
replaced by random hex; otherwise the random hex is appended. The path view is
minted into the caller `Pool` and dies with that pool; copy out
with `str_dup` or heap alloc if it must escape. The caller removes the path with
`fs_remove` (empty directories only today). `fs_create_temp` also returns an
open `File` (`[[provides]]`; close it).

`fs_realpath` resolves to an absolute logical path (follows symlinks).
`fs_readlink` returns the symlink target as a logical path (unsupported on
Win32 yet; returns `!ok`).

Not yet: permissions, owner, atime, `lstat`, symlink kind, `fstat`, recursive walk, or `mmap`. Win32 I/O uses `CreateFile` / `FindFirstFile` and follows the same result rules. `path_to_sys` is applied before each call, so callers pass logical slash paths.

## `os`

- `(bool, char[..]) os_env(const char[..] key)`: present? + view into the process environment (bool-first lookup), valid until the next `os_set_env` of that key (on Win32, until the next `os_env` or `os_set_env`). A missing key is `(false, empty)`.
- `bool os_set_env(const char[..] key, const char[..] val)`: empty `val` unsets. False on failure, or if a NUL-terminated copy cannot be made (internal stack buffer, 4 KiB).
- `(char[..], bool) os_temp_dir(Pool* p)`: default temporary directory as a logical slash path minted into `p` (`$TMPDIR` or `/tmp` on POSIX; `GetTempPath` on Win32). Does not create the directory. Trailing slashes are trimmed except for a root path.
- `(char[..], bool) os_cwd(Pool* p)`: current directory as a logical slash path minted into `p`. False if the call fails or `p` is null.
- `(char[..], bool) os_home(Pool* p)`: user home (`$HOME` / `USERPROFILE`).
- `(char[..], bool) os_user_config_dir(Pool* p)`: `$XDG_CONFIG_HOME` or `~/.config`; `APPDATA` on Win32.
- `(char[..], bool) os_cache_dir(Pool* p)`: `$XDG_CACHE_HOME` or `~/.cache`; `LOCALAPPDATA` on Win32.
- `(char[..], bool) os_runtime_dir(Pool* p)`: `$XDG_RUNTIME_DIR` when absolute; else macOS `~/Library/Caches`, Win32 `LOCALAPPDATA`, or `/tmp`.
- `(char[..], bool) os_hostname(Pool* p)`: host name (`gethostname` / `GetComputerName`).
- `(char[..], bool) os_username(Pool* p)`: login name (`getpwuid(getuid())` / `GetUserNameA`; falls back to `$USER`/`$LOGNAME` or `%USERNAME%`).
- `bool os_chdir(const char[..] path)`: `path` is logical; Win32 converts with `path_to_sys`.
- `void os_sleep_ms(int64_t ms)`: `ms < 0` is treated as 0. On Win32, values
  above one billion milliseconds are clamped; on POSIX there is no upper clamp.
- `int64_t os_mono_ns()`: monotonic nanoseconds since an arbitrary epoch; 0 if unavailable.
  For cryptographically secure bytes, see [rand](rand.md) (not a wall clock or PRNG).
- `void os_exit(int code)`: does not return.
- `(char[..], bool) os_look_path(Pool* p, const char[..] name)`: resolve a bare name via `PATH` (or return `name` when it contains `/`). Path view is minted into `p`.

### `Cmd`

Argv spawn (no shell). Do not copy `Cmd` by value. Zero-init then `init`.

```c
struct Cmd {
    static void* native;
};

enum { StdIn = 0, StdOut = 1, StdErr = 2 };
enum { IoInherit = 0, IoNull = 1 };

void (Cmd* c).init(const char[..] path, const char[..]* args, size_t nargs);
bool (Cmd* c).dir(const char[..] d);
bool (Cmd* c).env(const char[..] key, const char[..] val);
bool (Cmd* c).stdio(int which, int mode);   /* IoInherit | IoNull */
(File, bool) (Cmd* c).pipe(int which);      /* parent end; StdIn write, StdOut/Err read */
bool (Cmd* c).start();
(int, bool) (Cmd* c).wait();            /* block; may already be reaped by Poll */
void (Cmd* c).close();                  /* kill+reap if still running */
```

- `init`: `path` is the program; `args` are the remaining argv. Bare names are resolved with `os_look_path` on `start`.
- Unset stdio defaults to inherit. `IoNull` connects that stream to `/dev/null` (or `NUL`). `pipe` overrides that stream.
- No `try_wait`: use `Poll` to learn that a child has exited, then `wait` for the status (Poll may reap; `wait` still returns the code).

### `Poll`

Wait on `File` and/or `Cmd` without a `File*`/`Cmd*` union slot.

```c
enum : unsigned { PollIn = 1, PollOut = 2, PollHup = 4, PollErr = 8 };

struct Poll {
    static void* native;
};

void (Poll* p).init();
bool (Poll* p).add_file([[retains]] File* f, unsigned events);
bool (Poll* p).add_cmd([[retains]] Cmd* c);
(int, bool) (Poll* p).wait(int64_t timeout_ms); /* n_ready; 0 = timeout */
int (Poll* p).ready_count();
(File*, unsigned) (Poll* p).ready_file(int i);
Cmd* (Poll* p).ready_cmd(int i);
void (Poll* p).reset();
void (Poll* p).close();
```

- Duplicate `add_*` of the same object fails. Cap is currently 16 registrations.
- `timeout_ms < 0` blocks; `0` is non-blocking.
- After `wait`, index `0 .. ready_count-1`; each slot is either a file (`ready_file`) or a cmd (`ready_cmd`).
- Win32 `add_file`: named pipes use `PeekNamedPipe`; Winsock sockets from
  `file_from_winsock` use `select` (readable / writable / error).

Not yet: PTY/foreground, shell-form (`sh -c` / `cmd.exe /C`), `Cmd.wait` timeout, signals, or process groups.

## `tty`

Host terminal plumbing (no Kitty protocol or alternate-screen API). Methods
cannot attach to `fs.File` from another package, so the API is free functions.
On Win32, `tty_set_raw` also enables VT input/processing, mouse input, and
UTF-8 code pages; that is host console setup, not a portable mouse/color API.

```c
#include <tty>

struct WinSize { int rows; int cols; };

bool tty_isatty(File* f);
bool tty_set_raw(File* f);      /* save attrs; enter raw */
bool tty_set_cooked(File* f);   /* restore attrs from set_raw */
void tty_reapply_editor_mode(File* f); /* Win32: restore VT/editor modes; POSIX: no-op */
(WinSize, bool) tty_size(File* f);
bool tty_wait_readable(File* f, int timeout_ms); /* <0 block; 0 non-block */
(File, bool) tty_stdin();   /* borrow fd/handle 0 */
(File, bool) tty_stdout();
(File, bool) tty_stderr();
```

- `tty_stdin` / `stdout` / `stderr` use `file_from_fd_borrow` (or Win32 handle borrow). `File.close` does not close the process stdio descriptors.
- `set_cooked` restores the attributes saved by a prior `set_raw` on the same fd/handle; without a save it returns false.
- `tty_reapply_editor_mode` restores Win32 console modes after a child or editor may have changed them; on POSIX it is a no-op.
- `tty_wait_readable` waits for input on `f` (`timeout_ms < 0` blocks; `0` is non-blocking). POSIX uses `poll`; Win32 polls console input events or named-pipe availability.
- Buffering stays in `fs`: compose with `writer_from_file` / `reader_from_file`. Flush before mode changes. `Poll` / `isatty` / `size` see the underlying `File` only.

## `crash`

Process-fatal funnel (no `recover`). Linked into every `modc` build so
runtime checks (bounds + null receivers + size overflow + integer division +
signed overflow; omit with `--release`; inventory in [safety.md](safety.md))
and `<assert.h>` share one death path.
Import the package to
call `panic` / `crash_init` from user code:

```c
#include <crash>

typedef void (*CrashCleanup)();

void crash_init(CrashCleanup fn); /* register cleanup + install fault handlers */

overload void panic(const char[..] msg);
overload void panic(const char[..] file, int line, const char[..] msg);
```

- `crash_init(term_close)` registers a LIFO cleanup and installs SEGV/ABRT/FPE(/BUS)
  handlers (Unix) or a vectored exception handler (Windows). Pass `NULL` to only
  install fault handlers. Call again to push another cleanup (cap 8).
- On fatal (panic, bounds/null/assert, or a handled fault signal): run cleanups,
  write a one-line message to stderr, then `abort` / re-raise. Fault lines look
  like `crash: SIGSEGV` (Unix) or `crash: access violation` (Windows). Bounds
  traps that hit exactly `index == len` add an off-by-one hint (`valid 0..len-1`).
- `__modc_bounds_fail` / `__modc_null_fail` / `__modc_size_fail` /
  `__modc_div_fail` / `__modc_overflow_fail` / `__modc_shift_fail` /
  `__modc_assert_fail` / `__modc_fatal` are the compiler and assert entry
  points (same funnel). `__modc_i64_mul_ovf` is a non-fatal helper used by
  signed 64-bit mul checks.
