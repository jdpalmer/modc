# %C packages

%C packages are `.mc` file directories (or single `.mc` files) brought into scope with package-aware `#include` directives. They support the full %C dialect (including `const`, auto-inline, and methods) and mix with C headers and prebuilt binary libraries.

Declare third-party dependencies in `modc.ini`, fetch them with `modc vendor`, and include them by package name.

This guide covers package mechanics, package resolution, and the interaction between vendoring and linking. For a brief introduction, see [Your first package](#your-first-package) below.

**Distribution unit:** depend on `.mc` source packages (and `modc vendor`).
`.pkg.o` / `.pkg.mc` are a local build cache, not a cross-version `%C`↔`%C`
binary ABI. Stable link names for foreign or long-lived C boundaries are
unmangled free functions; see [stability.md](stability.md) and
[interop.md](interop.md).

## Your first package

A package is either a single `name.mc` file or a directory containing `.mc` files. Consider a small game project containing a local `util` package:

```text
mygame/
  main.mc
  util/
    mod.mc
```

```c
// util/mod.mc
int clamp(int x, int lo, int hi) {
    if (x < lo) {
        return lo;
    }
    if (x > hi) {
        return hi;
    }
    return x;
}
```

Use `#include` to bring a package into scope. Quotes search relative to the including file first; angle brackets search package roots. Unlike C, no header file (`util.h`) is required: every non-`static` declaration in the package is part of its public API, while `static` declarations are **package-private** (visible to all `.mc` files in that package, hidden from including files).

```c
/* main.mc */
#include "util"

int main() {
    return clamp(50, 0, 10) == 10 ? 0 : 1;
}
```

```bash
modc build
```

Every `.mc` file acts as its own translation unit for parsing, but the package
shares one symbol space and one cached `pkg.o`. Importers see the union of all
non-`static` declarations across all files in a package. The compiler type-prescans
the whole package (names, then bodies, then layouts) before function/method
signatures, so types, methods, and by-value embeds work across files regardless of
basename order, like a Go package. Only immediate `*.mc` files in a directory
belong to that package; subdirectories are treated as distinct packages.

## Package-private `static`

At file scope, `static` means package-private (not C file-local):

```c
static int helper() { return 1; }  /* callable from sibling .mc in this package */
static struct Node { … };          /* type name hidden from importers */
static enum { Cap = 16 };          /* enumerators package-private */
static int g;                      /* package-private global */
```

Function-local `static` keeps ordinary C rules (static storage duration). There is
no separate file-private spelling.

`static` on a pointer field inside a struct remains package-private field access
(see below). Public functions, variables, typedefs, and types must not mention
package-private types in their signatures or fields.

Single-file packages (`#include "foo"` → `foo.mc`) use the `.mc` path as their
package identity when they sit beside other packages in a mixed directory, so
`static` in `foo.mc` is not visible to sibling `bar.mc` files.

## Methods and linker names

Methods attach to a struct or union pointer type, declared as `void (Window* w).show()` and called using dot-syntax (`w.show()`). They may be defined outside the type’s origin package; include the defining package to use them. Linker symbols are mangled as `{type_package}_{type}_{method}__{params}` (the type’s origin package, not the defining file; `__v` when there are no post-receiver params). The type tag is converted to lowercase, and any slashes (`/`) in the package path become underscores (`_`). For example, if `Window` originates in package `modui`, `(Window* w).show` resolves to `modui_window_show__v` even when another package defines the method. Standard free functions retain their source name unless explicitly marked with `overload`. See [methods.md](methods.md) for complete rules.

## Package-private fields

Placing `static` before a pointer field inside a struct or union makes that field package-private. Inside the defining package, it keeps its full type and normal access. Outside importers see the memory layout slot, but cannot read or write the field directly.

Use this to encapsulate backend native handles (`GtkWidget*`, `HWND`, etc.) without exposing third-party SDK types in your public API. Non-pointer `static` fields are rejected by the compiler.

```c
/* ui_gtk/mod.mc: backend package; not imported by apps */
#include <gtk/gtk.h>

struct Window {
    static GtkWidget* widget;
    int id;
};

int
window_get_id(Window* w)
{
    w.widget = 0;   /* OK: same package, fully typed */
    return w.id;
}
```

```c
/* main.mc: includes the portable facade only */
#include <modui>

int
main()
{
    Window* w;

    w = window_open(640, 480, "hi");
    /* w.widget = 0;  error: field 'widget' is static (package-private) */
    return w == 0 ? 1 : 0;
}
```

Including files can manipulate `Window` and `Window*` directly because the memory layout accounts for the pointer slot, without gaining access to `GtkWidget` types unless they explicitly `#include <gtk/gtk.h>`. Header symbols included in another package are never re-exported, except when the includer is a package `bridge.mc`, whose includes form the package C surface (package-visible, linked to host objects). See `test/pkg_encap*`.

## Pools and `char[..]`

`T[..]` / `char[..]` is a length-aware header like `T*`: ownership is
convention, not a language attribute. Prefer `char[..]` in structs and APIs
when you need bounds; use `char*` at foreign NUL boundaries.

**Heap builtins:** `alloc(T)` → `T*`, `alloc(T, n)` → `T[..]` (uninitialized;
`NULL` / empty on OOM). Free with builtin `free(p)` / `free(s)` (no
`<stdlib.h>`). Mutate in place: `reserve` / `push` / `append` on any
`T[..]*`. Copy into an existing window with
`copy(dst, src)` (`T[..]` / `T[N]`; requires `len(src) <= len(dst)`, traps if
not unless `--release`). The `str` package adds null-tolerant heap wrappers
(`str_reserve` / `str_append` / `str_append_byte` / `str_set` / `str_free`,
plus factory `str_dup`) and **reader methods** on `char[..]` (`s.eq`,
`s.find`, …). Only `free` / `str_free` headers these created (or that you
treat as malloc owners), not literals, subslices, or pool views.

```c
char[..] name = {0};

{
    auto (n, ok) = str_dup("jem");
    if (!ok) {
        return;
    }
    name = n;
}
append(&name, "!");
free(name);
```

**Ok-tuple order:** factories and I/O that mint a result use `(T, bool)`
(`str_dup`, `path_join`, `file_open`, `os_cwd`, …). Lookups / searches /
parses that answer “present?” use `(bool, T)` (`s.find`, `os_env`,
`s.to_long`).

**Pools:** create with `pool p { … }` only (auto-freed at block end). Builtin
`Pool` methods mint into the bump region (valid until block end / `p.free()` /
`p.reset()`): `p.alloc(T)` → `T*`, `p.alloc(T, n)` → `T[..]`, plus in-place
`p.copy` / `p.append` / `p.push` / `p.join` / `p.replace` / `p.cstr`. Bare
`append` inside the block is still heap. Do not invent a parallel
`{ ptr, len, cap }` type; that is already `T[..]`.

```c
pool p {
    char[..] out = {0};
    char[..] chunk = {0};
    int[..] xs = p.alloc(int, 8);
    int* n = p.alloc(int);

    *n = 1;
    xs[0] = *n;
    p.copy(&chunk, "part");
    p.append(&out, chunk);
    out.eq("part");
}
```

Mutator operations on pools are methods on `Pool` / `Pool*`; heap growth stays
free builtins. See `test/pool_pkg_test.mc` for examples.

For routine string reads/compares/search, use `char[..]` methods (`s.eq`,
`s.starts_with`, `s.find`, …). String literals belong on `const char[..]` (or
`const?` passthrough parameters): pass `"..."` where a `const` / `const?`
`char[..]` is expected (for example `a.eq("x")`). You do not need
`str_from_cstr` for literals; that helper and `*_cstr` are for foreign
NUL-terminated `char*`. Heap owners: `str_dup` / `str_append` / `str_free`
(or bare `append` / `free`). Region builds: `pool p { … }` (`p.copy`,
`p.append`, `p.join`, `p.replace`). Export to C with `cstr_write(buf, s)`,
`cstr(s)`, or `p.cstr(s)`. See [arrays.md](arrays.md) and [const.md](const.md).

## How package includes resolve

The include form determines search order; the resolved artifact determines
whether the compiler treats it as a package or a textual header:

- `#include "a/b"` searches relative to the including file first, then the
  project root, vendored trees, explicit package roots, and the standard
  library. Use this form for packages beside the including file.
- `#include <a/b>` searches vendored trees, explicit package roots, and the
  standard library; it does not search beside the including file. Use `-M dir`
  or `MODC_PATH` for additional roots.
- A hit that is a package directory or `.mc` file adds a package dependency
  and exposes its public API; its source is never textually pasted into the
  current translation unit.
- A hit that is an ordinary file is textually included as a header. If both a
  package and a header match, the compiler reports an ambiguity.

When including vendored packages, write `#include <math>` rather than
`#include <vendor/math>`. Explicit package roots are directories supplied via
`-M dir` or the `MODC_PATH` environment variable (`;`-separated on Windows,
`:`-separated elsewhere).

The standard library package root contains `str`, `path`, `fs`, `os`, `tty`,
`crash`, `utf8`, `term`, `net`, `http`, `json`, `url`, and `rand`. It checks
`MODC_PKG` first, then `$PREFIX/lib/modc/pkg` adjacent to the binary, and
finally the compiler repository build root.

Package targets can be single `.mc` files or directories (where `mod.mc` loads
first if present). Cyclic package dependencies are prohibited. `modc` uses no
central package registry; packages are defined via Git URLs in `modc.ini` and
downloaded locally into `vendor/`.

## Vendoring dependencies

Applications declare direct dependencies in `modc.ini`, lock the resolved dependency tree in `modc.lock`, and fetch source dependencies into `vendor/` using `modc vendor`.

```text
mygame/
  modc.ini              ← direct deps (you edit)
  modc.lock             ← pinned revisions (generated)
  main.mc
  engine/               ← local packages
    window/
      mod.mc
  vendor/               ← third-party packages (generated or committed)
    math/
      mod.mc
    log.mc
```

```c
/* main.mc */
#include "engine/window"  /* local package: path is the identity */
#include <math>            /* found under vendor/math */
#include <log>             /* found under vendor/log.mc */
```

### Writing `modc.ini`

Applications list direct dependencies only; section names match the package name used in `#include`.

```ini
# mygame/modc.ini

[deps.math]
git = https://github.com/you/modc-math.git
tag = v1.0.0

[deps.log]
git = https://github.com/you/modc-log.git
rev = abc123def4567890
```

Each dependency entry must specify a `git` URL and exactly one version pin (`tag`, `rev`, or `branch`). Allowed URL shapes: `https://`, `http://`, `ssh://`, `git://`, `file://`, or scp-like `[user@]host:path`. Leading `-` and control characters are rejected (argv-injection hygiene). Dependency names are single portable path components. Set `subdir = path` if a package resides within a subfolder of a monorepo; it must be relative and cannot contain `.` or `..` path components. Prefer library-authored `[package] root` for ordinary layout nesting; reserve consumer `subdir` for monorepos.

Library packages publish their own `modc.ini` at their repository root or subdirectory declaring their dependencies. Libraries define a `[package]` section matching their package include name and do not commit a `vendor/` folder.

```ini
# modc-log/modc.ini: library manifest

[package]
name = log

[deps.other]
git = https://github.com/you/modc-other.git
tag = v0.3
```

The `[package] name` should match the package name consumers use in
`[deps.log]`.

When the repository root holds README, examples, and other chrome, put `.mc`
sources in a subdirectory and declare it with `root`:

```ini
# modui/modc.ini
[package]
name = modui
root = src
```

`root` is a relative path without `.` or `..` components. Import resolution and
`modc test` open `dir/root` as the package source directory; `modc vendor`
materializes `vendor/<name>/` from that tree (after any consumer `subdir`).
Consumers still pin with `[deps.modui]`, with no `subdir` unless the package
lives inside a monorepo. Method linker prefixes use `[package] name` (or the
identity directory) so a `root = src` layout does not mangle as `src_`.

### Running `modc vendor`

Execute the vendor workflow from your project root:

```bash
git clone https://github.com/you/mygame.git
cd mygame
modc vendor
modc build
```

`modc vendor` recursively evaluates `modc.ini` manifests across all dependencies, converts `tag` and `branch` references to concrete Git commit hashes, and deduplicates packages by package name. Conflicting pins for the same package name raise an error. Dependency trees containing symbolic links are rejected. The complete tree is staged before `vendor/` and `modc.lock` are replaced, so a clone or copy failure preserves the previous vendored state. The command requires `git` on `PATH`.

Use `modc vendor --check` in CI to verify that each `vendor/<name>/` tree matches
both its lockfile revision and the content digest recorded at materialize time
(hand-edits fail the check). Use `modc vendor -C dir` to target another project
root, and `-v` to inspect underlying Git operations.

### Lockfiles and workflows

Commit the generated `modc.lock` file to version control to pin dependency
revisions. Each vendored tree includes a `.modc-vendor-rev` file with the git
revision and a content digest; `--check` and the build-cache freeze require both
to match. Hand-editing `vendor/` breaks the digest so builds rehash sources
instead of trusting the lock-only freeze.

```ini
# modc lockfile v1

[pkg.math]
git = https://github.com/you/modc-math.git
rev = abc123def4567890abcdef1234567890abcdef12

[pkg.log]
git = https://github.com/you/modc-log.git
rev = deadbeefdeadbeefdeadbeefdeadbeefdeadbeef
```

Projects can adopt a fetch-on-build workflow (omitting `vendor/` from source control and fetching on clone) or a zero-fetch workflow (committing `vendor/` directly so consumers can build offline). In both cases, the application root owns `vendor/` and resolves global version pins. Transitive dependencies are flattened at the app level, ensuring diamond dependencies (`A → B` and `C → B`) resolve to a single `vendor/b/` instance.

## Mixing with C libraries

Packages declare system library and native linking requirements directly within source code; they do not replace `#include` directives.

```c
/* engine/window/mod.mc */
#pragma modc c_libs(glfw)

#include <GLFW/glfw3.h>

GLFWwindow *
window_open(int w, int h, char* title)
{
    return glfwCreateWindow(w, h, title, 0, 0);
}
```

```c
/* main.mc */
#include "engine/window"
#include <GLFW/glfw3.h>    /* needed if this file names GLFWwindow */

int
main()
{
    GLFWwindow* w;

    w = window_open(800, 600, "hi");
    return w == 0 ? 1 : 0;
}
```

`#pragma modc c_libs(a, b)` tells `modc build` / `modc run` to add `-la -lb`.
On Linux, a quoted versioned ELF SONAME such as `":libcurl.so.4"` requests
the exact filename (`-l:libcurl.so.4`) without needing an unversioned linker
symlink. This form is for GNU-compatible Linux linkers; the library must still
be installed. Exact names are restricted to `:lib` followed by ASCII letters,
digits, `_`, `-`, or `+`, then `.so.` and a dot-separated numeric version.
Paths and linker options are not accepted as library names.
On Apple hosts, `#pragma modc frameworks(…)` does the same for frameworks.
`#pragma modc c_sources(path, …)` compiles C-family source files (`.c`, `.m`,
`.cpp`, `.cxx`, `.mm`) located relative to the declaring `.mc` file and folds
them into that package's `.pkg.o` (`ld -r`). Only packages in the dependency graph
contribute sources. C++ shims must expose `extern "C"` entry points; override
the host compilers with `MODC_CC` / `MODC_CXX` (defaults: `$CC`/`cc` and
`$CXX`/`c++`).

Each package builds three products beside the package directory (or
`stem.pkg.*` next to a single-file package):

- **`.pkg.mc`**: generated interface `%C` (public structs, prototypes,
  attributes; no bodies). Package includers parse this file for the API.
- **`.pkg.o`**: compiled package object (including that package's
  `c_sources`).
- **`.pkg.meta`**: INI bookkeeping (`[build]` digests including folded
  `csrc`, `[needs]` dependency iface hashes, `[link]` libs/frameworks/
  csources), same dialect as `modc.ini`.
- **`.pkg.deps`**: content hashes of non-package headers and `#embed` files
  opened while building the package (including `-I` hits).

Rebuild `.pkg.o` when sources, `c_sources`, compile knobs, opened external
headers, or a dependency's `.pkg.mc` change. Impl-only edits do not cascade to importers. Packages under `vendor/` may **freeze** source hashing to `modc.lock` when
`.modc-vendor-rev` matches the lock revision and its content digest still
matches the tree (like FPC `-Ur`, but edits are detected); hits still require a
matching `.pkg.meta`. Generated `.pkg.*` files are gitignored; `modc clean`
deletes them (and any leftover `.modc-cache`).

Header inclusion priority follows [interop.md](interop.md) (`modc` stubs, then
`-I` paths, then system headers). C header symbols remain strictly scoped to the
`.mc` file where included and are never re-exported. If a foreign C type like
`GLFWwindow` appears in a signature consumed by an importer, that importer must
explicitly `#include` the relevant header. Pass-through flags after `--` go
straight to the linker (for example `modc build main.mc -- -lGL`).

## Driver commands that touch packages

Most day-to-day commands already understand packages. `modc vendor` resolves
`modc.ini` into `modc.lock` and `vendor/`. `modc check file.mc` resolves
package dependencies and type-checks the graph's **API surface** (types, signatures, globals;
function bodies are skipped, like FPC's interface parse), reusing
`.pkg.mc` when valid under the same knobs as `build` (including a stamp of
the running `modc` binary, so a rebuilt driver cannot inherit a hit from an
older one). **`check` is not a safety gate:** body-level diagnostics
(dead-init, ownership contracts, …) run only on `modc build` / `test`, and
`check` may exit 0 when only those body issues exist. Prefer `build` or
`test` in CI.
`modc build` (with a file, a directory, or `.` by default) compiles the root
plus its packages, applies `c_libs` / frameworks, and links; directory roots
omit `*_test.mc`. The project root is inferred automatically, so `modc build`
works without `-M .` (`-M .` remains accepted). `modc install` builds for the host and publishes the binary into
`$MODC_BIN` (or `~/bin` / `%LOCALAPPDATA%\modc\bin`) for developer PATH use;
it is not a package registry or end-user installer. `modc clean` removes
`.pkg.*` artifacts (and leftover `.modc-cache`).
`modc test`
discovers `*_test.mc` files and builds them with the usual project-root and
package-include rules; see [modc-test.md](modc-test.md).
`modc doc` extracts package API docs from comments above non-`static`
declarations ([modc-doc.md](modc-doc.md)), and `modc format` rewrites `.mc` files in
place ([modc-format.md](modc-format.md)). `modc emit` still emits QBE for one translation
unit; package includes must resolve even then.

Extra package roots come from `-M dir` or `MODC_PATH`; override the stdlib root
with `MODC_PKG`. The familiar `-I`, `-D`, and `--no-system-includes` flags
still apply to the C lane, and everything after `--` is linker passthrough.
