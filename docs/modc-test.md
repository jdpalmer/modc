# Testing

`modc test` is the portable test runner for `%C`. It discovers `*_test.mc`
files, builds each as an independent executable (same pipeline as `modc run` /
`modc build`), and reports `ok` or `FAIL`. Normal build mechanics (package includes,
`#pragma modc c_libs`, `-M` search paths, `--target`) all apply.

Compiler-tree CI uses three layers:

1. **Portable package tests**: `./modc test test` (immediate `test/*_test.mc`;
   works with `--target=windows` via Wine/CrossOver when tools are installed).
   Argv-sensitive cases live under `test/special/`.
2. **Selftest (corpus)**: `./modc selftest` runs three in-process lanes (no
   shell or Make):
   - **`*_fail.mc`**: must fail check; `// fail: F:...` and optional
     `// fail: flags: ...`
   - **`*_ok.mc`**: must typecheck; optional `// ok: flags: ...`
   - **`*_run.mc`**: emit/link/run leftovers (C drivers, `.qbe.expect`,
     `.emitflags`, ABI `*_host.c`)
3. **Special**: `make check-special` runs thin host checks (vendor, cache,
   format, doc, includes).

`make check` runs `./modc test test`, argv-sensitive specials, testdriver, and
`./modc selftest`.

`make check-http-tls` additionally exercises untrusted, trusted, and
hostname-mismatched local HTTPS on macOS and Linux. It requires the `openssl`
command and uses a disposable CA scoped to the test process; it does not change
the system trust store.

`make check-http-abi` compares the hosted HTTP ABI declarations with installed
libcurl headers and a Win64 SDK using `x86_64-w64-mingw32-gcc` (override with
`WINHTTP_CC`).

## Writing tests

### `*_test.mc` (package / runnable)

Name test files `*_test.mc` (for example, `add_test.mc`) alongside the package
code they test. Directory builds (`modc build dir`) and package imports exclude
`*_test.mc` files so test entry points are never linked into production builds.

```c
#include <mypkg>

#include <assert.h>

int main() {
    assert(add(2, 3) == 5);
    assert_eq(add(1, 1), 2);
    return 0;
}
```

Each test file compiles as an independent program: exit `0` passes, while
non-zero (such as an `assert` abort) fails.

### `*_fail.mc` (expect-fail)

Discovered by `modc selftest`. Leading comment directives declare the expected
diagnostic:

```c
// fail: flags: -M $ROOT
// fail: F:cannot use null pointer to Buf

int bad() {
    return (int)len((Buf*)0);
}
```

`$ROOT` expands to the working directory (or `MODC_SELFTEST_ROOT`).

### `*_ok.mc` (must typecheck)

Discovered by `modc selftest`. Optional flags:

```c
// ok: flags: -Ftest/fwk_root

#include <Dummy/Dummy.h>
```

### `*_run.mc` (emit / link / run)

Lower-level emit and link cases for selftest: C `*_main.c` / `*_host.c`
drivers, `.qbe.expect`, `.emitflags`. Prefer `*_test.mc` when the case has a
plain `%C` `main`.

### Assertion macros

Hosted environments provide two assertion macros via
[assert.h](../src/host/include/assert.h). `assert(expr)` aborts and prints
`file:line: assert failed: <expr>` when `expr` is false. `assert_eq(a, b)`
aborts unless `a == b`, printing `a == b` on failure. Defining `NDEBUG` disables
both macros. Tests use standard process exit codes and normal stdout/stderr
rather than a custom test framework.

## Command usage

```sh
modc test [options] [dir|file_test.mc] [-- program-args...]
modc selftest [options]
```

With no path, `modc test` scans `.` for immediate `*_test.mc` files
(non-recursive). A directory argument scans that directory the same way; a path
ending in `*_test.mc` runs that single file. Matched files are sorted
alphabetically before running. Finding zero tests in a valid directory prints a
"no tests" message and exits `0`. A missing or invalid path is an error.

```sh
./modc test -M test test/testdriver
./modc test --target=windows test/add_test.mc   # CrossOver/Wine when available
./modc selftest                                 # *_fail / *_ok / *_run
make check                                      # test + selftest
```

Supported build flags: `-D`, `-I`, `-M`, `-F`, `--no-system-includes`,
`--target`, `-v`, `-h`. Arguments after `--` are passed to each test binary at
runtime (like `modc run`) rather than to the compiler or linker.

### Output and exit status

Results print to stdout, one tab-separated line per file:

```text
ok	test/testdriver/add_test.mc
FAIL	pkg/broken_test.mc	(exit 1)
```

Exits `0` if all tests pass (or none are found), and `1` if any test fails.
