# Using %C with C

%C uses the native C ABI: real headers, the host linker, and no FFI wrappers or code generators. The compiler reads every declaration in one of two contexts: `.mc` sources and `#include` headers. Both use the same frontend parser, with dialect rules determined by context.

For a quick overview of dialect rules, see [dialect.md](dialect.md).

## Context model

Every declaration processed by `modc` belongs to exactly one context:

| Context    | What                                                                            |
| ---------- | ------------------------------------------------------------------------------- |
| **Source** | .mc files passed directly to modc or pulled in via package-aware `#include`.     |
| **Header** | Code included via #include "..." or #include <...>, along with expanded macros. |

Classification is mechanical: `.mc` translation units are user source; all other files are headers.

## Dialect rules vs C headers

| Topic                     | Source                                               | Headers                               |
| ------------------------- | ---------------------------------------------------- | ------------------------------------- |
| Field access              | Dot operator only (p.x)                              | Arrow allowed (p->x)                  |
| Qualifiers and Specifiers | `const` / `const?` allowed; volatile, restrict, register rejected | Allowed                               |
| Integer Types             | Fixed-width types required (int64_t)                 | Host ABI long / long long permitted   |
| Declarations              | One declaration per statement                        | Multi-declarators allowed (int a, b;) |
| Conditional Assignment    | Requires explicit parenthesization ((x = ...))       | Standard C rules                      |
| Control Flow              | Mandatory braces for if, for, while                  | Optional braces                       |
| Switch Statements         | Requires `break` or `[[fallthrough]];`               | Implicit fallthrough allowed          |
| Function Declarations     | Explicit `extern` prototypes for foreign functions only | Standard C prototypes allowed     |
| Vendor attributes         | Rejected                                             | Ignored (`__attribute__`, `__declspec`, `__asm` / Darwin aliases, calling conventions, …) |
| C23 attributes            | `[[fallthrough]]` / `[[maybe_unused]]` / `[[nodiscard]]` / `[[retains]]` / `[[releases]]` / `[[provides]]` / `[[deprecated]]` / `[[format(printf\|scanf, N)]]` honored; `[[unsequenced]]` / `[[reproducible]]` ignored; unknown unscoped names rejected; scoped (`gnu::…`) ignored | Parsed; same semantics when present; unknown ignored |
| C23 `enum : type`         | Fixed underlying integer type; anon enumerators are that type (flags); tagged enums stay distinct | Same |
| Tag / ordinary names      | Unified: no tag↔func/var clash                       | Homonyms allowed (POSIX `if_nameindex`, …); bare name prefers the function/var |

## Build system and driver integration

Dependencies are typically declared directly inside user source files:

```c
#pragma modc c_libs(m)
#pragma modc frameworks(OpenGL)
#pragma modc c_sources(shim.c)   // fold foreign C/ObjC/C++ into .pkg.o
```

Use package-aware `#include <package>` for pure %C packages, and ordinary header `#include` with link pragmas for native C libraries and platform SDKs. Free functions without `overload` keep their source symbol names for direct C calls; object methods mangle as `pkg_type_method__params`.

## Foreign function declarations

A file may declare a native C function directly when a separate header is not
needed:

```c
extern int native_add(int a, int b);
```

These declarations are file-local and are not exported by the package. They
must have file scope, use `extern`, and cannot declare methods or overloads.
Ranged and tuple parameter or return types are not C ABI types and cannot be
used directly. Normal %C functions still need no prototypes; an `extern`
declaration cannot share a name with a known package function. A native
`c_sources` definition is allowed.

The declaration must match the actual C ABI, including widths, variadic
arguments, callbacks, and platform-specific calling conventions. The compiler
cannot verify the implementation in a native library. Use a header or C shim
when the needed ABI cannot be expressed safely in %C; unresolved symbols are
reported by the linker.

## Hosted include stubs

`modc` ships curated headers under `lib/modc/include` (in-tree: `src/host/include`).
They are searched **before** host system include paths, so `#include <stdint.h>`,
`#include <unistd.h>`, `#include <math.h>`, or `#include <windows.h>` resolve to
the stub, then link against the real libc, libm, or `kernel32`.

The stubs are a **deliberate subset**: freestanding/hosted C (`stdio`, `stdlib`,
`math`, …), POSIX pieces needed by the `fs` / `os` packages (`unistd`, `fcntl`,
`sys/stat`, `dirent`, `poll`, `time`, `sys/wait`, `signal`), and on non-Windows
also `mkdtemp` / `mkstemp`, `access` / `dup`, `realpath` / `readlink` /
`symlink`, `chmod` / `ftruncate`, `execvp` / `execlp`, `gethostname`,
`getuid` / `getpwuid` (`pwd.h`). Thin
Win32 surface (`windows.h` with the `*A` APIs those packages call, including
`GetFullPathNameA` / `GetComputerNameA` / `GetUserNameA`). Prefer growing a stub
when a package needs a new call; use `#pragma modc c_sources(...)` for large
native code. Parsing full installed Windows/GTK SDK trees is **not** a goal:
stubs plus ordinary C headers are the supported surface. In particular, do not
`#include` the system `<math.h>` on Apple (it uses `_Float16`); use the curated
stub and `#pragma modc c_libs(m)` when linking. Classification helpers
`isnan` / `isinf` / `isfinite` are expression macros in the stub.

On Windows (`--target=windows` / `_WIN32`), some CRT "globals" are not
dllimport data; QBE `amd64_win` would emit `__imp_*` loads that MinGW/UCRT
do not provide. Stubs mirror MinGW/MSVC accessors instead:

- `stdin` / `stdout` / `stderr` → `__acrt_iob_func(0|1|2)` (`stdio.h`)
- `errno` → `*_errno()` (`errno.h`)
- `environ` → `*__p__environ()` (`unistd.h`)

**Not stubbed yet** (same accessor pattern if ever exposed): `_fmode`,
`_pgmptr`, `_doserrno`, `_sys_nerr` / `_sys_errlist`, and the deprecated
`daylight` / `timezone` / `tzname` time globals. Prefer Win32 APIs or
`getenv` until a package needs those names.

The preprocessor supports the usual `#define` / `#include` / `#if` subset used by
most headers (including correct `|` / `^` / `&` and relational vs equality
precedence), plus C23-style `#embed` for compile-time binary blobs (see
[arrays.md](arrays.md); `prefix` / `suffix` / `if_empty` / `__has_embed` are
intentionally omitted). Obscure or SDK-only preprocessor features are out of
scope; extend a stub instead of growing `pp.c`. `#pragma once` deduplicates
includes; classic #ifndef include-guard heuristics are not used as a skip cache.

Package logic lives in `.mc` sources. Prefer hosted stubs (`unistd.h`,
`windows.h`, …) for reusable system APIs; small foreign function declarations
can also live directly in the `.mc` file that uses them.

The driver defines target platform macros (`__APPLE__`, `_WIN32`, and architecture flags) but omits `__GNUC__` to suppress heavy attribute macros. On Windows, object format (COFF/PE) and calling convention (Microsoft x64 via QBE `amd64_win`) are separate layers; linkers cannot rewrite SysV calls into Win64 ABI calls.

## Const across the boundary

User `.mc` source and headers both spell `const` (and user source may use
`const?` for passthrough). Header `const T *` maps to the same
`Type.is_readonly` as user `const`. String literals are const. Host
`<string.h>` / `<stdlib.h>` search APIs (`strchr`, `strstr`, `memchr`,
`bsearch`, …) are declared with `const?` so one libc symbol keeps call-site
constness. See [const.md](const.md).

## Printf / scanf formats

Calls to functions marked `[[format(printf, N)]]` or `[[format(scanf, N)]]`
(hermetic `printf` / `fprintf` / `snprintf` and `scanf` / `fscanf` / `sscanf`)
require a **string-literal** format at 1-based argument `N` in `.mc` (a cast
around a literal is fine). The literal is checked for arity and argument types.
A non-literal format is a compile-time error.

In `.mc`, classic unbounded sinks are `[[deprecated]]` on hermetic prototypes
(`gets`, `strcpy`, `strcat`, `sprintf`, `vsprintf`); calling them is a
compile-time error. Use `fgets`, `strncpy` / `memcpy`, `snprintf` /
`vsnprintf`, or length-aware `char[..]` helpers instead.

### `%s` and `char[..]`

For a literal format, a **bare** `%s` with a `char[..]` argument is rewritten
to `%.*s` with `(int)len(...)` and the slice base pointer. The view need not be
NUL-terminated (path slices, `os_env`, `path_join` results, and so on).

Flags, width, or precision on that conversion are **rejected** (for example
`%-20s`, `%.10s`, `%*s` with a `char[..]`). Use bare `%s` only. A fixed
`char[N]` is not rewritten that way: it decays to a pointer and keeps the
conversion (classic NUL-terminated C string). Prefer a `char[..]` with the
real length when the buffer is only partially filled.

Simple lowers: `printf("…\n")` → `puts`, `printf("%c", x)` → `putchar`.

Hosted `strlen` / `strcmp` / `strncmp` / `puts` are likewise length-aware when
every string argument is `char[..]` (or a string literal). `T[..]` never decays
to a pointer: use `ptr(s)` for a counted base (`memcpy`, `read`, …). Foreign
APIs that need a NUL C string take `cstr(s)` or `pool.cstr(s)`; `char[..]`
does not implicitly convert to `char*`.

### Caveats

1. **Literal formats only.** Non-literal formats are rejected in `.mc`. Build
   the message with a literal conversion string, or format into a buffer first.
2. **Embedded NULs.** `%.*s` prints at most `len` bytes but still stops at
   the first `'\0'`. Length-aware is not binary-safe.
3. **`len` is cast to `int`.** Views larger than `INT_MAX` would truncate the
   printed length (irrelevant for paths; relevant for huge buffers).
4. **Empty / null views.** `len == 0` is fine conceptually; some libcs are
   picky about a null base even with precision 0.
5. **Not scanf.** `scanf` `%s` still wants a mutable `char*`, not `char[..]`.
6. **Unwrapped C sinks.** Prefer `pool.cstr` / `cstr` at `fopen` / SQLite /
   similar; do not cast around the `char[..]` → `char*` ban.
