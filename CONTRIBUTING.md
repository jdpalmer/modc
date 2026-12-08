# Contributing to `modc`

Notes for contributors working on the `modc` compiler, standard library, and release packaging.

## Compiler architecture

`modc` is a small compiler for the %C dialect (about 40k LOC in `src/`) with a classic pipeline and a shared `Compiler` context. It lowers a typed AST directly to QBE text with no middle-end IR, and there are no immediate plans to make it self-hosting.

### Pipeline

| Stage | Entry | Notes |
|-------|-------|-------|
| Lex | `lex_pp_file` / lexer | Tokens; optional `TComment` for `modc format` |
| PP | same call path | Macros, includes, `#pragma modc …`; skipped `#if` branches jump to the next `#` directive |
| Parse | `parse_unit` | Recursive descent; builds AST and symbols. `opt.parse_only` skips function bodies (`modc check` API surface). |
| Type | `type_expr` (during parse) + `type_check_unit` | Conversions during parse; whole-unit passes after (skipped when `parse_only`; body diagnostics need `build`). `TyError` poison suppresses cascade diagnostics after a primary error. |
| Emit | `emit_qbe` / `emit_qbe_pkg` | QBE IL text |
| Link | `modc build` in `cli_build.c` | `modc-qbe` → host `cc`; per-package `.pkg.o` |

Package builds discover a package dependency graph (`pkg_discover`), typecheck the stitched units once, and emit per-package objects when caching. See [docs/packages.md](docs/packages.md).

### Source map (`src/`)

| File | Role |
|------|------|
| [ast.h](src/ast.h) | Shared types (`Compiler`, `Node`, `Type`, `Symbol`, …) and module APIs |
| [diag.c](src/diag.c) | Errors, spans, alloc / intern helpers |
| [langdoc.c](src/langdoc.c) | Canonical `modc doc <topic>` pages (baked; see [docs/modc-doc.md](docs/modc-doc.md)) |
| [lex.c](src/lex.c) | Lexer |
| [pp.c](src/pp.c) | Preprocessor |
| [parse.c](src/parse.c) | Parser → AST |
| [type.c](src/type.c) | Type pool, conversions, `type_expr` |
| [symbol.c](src/symbol.c) | Symbol table, overloads, methods, mangling |
| [check.c](src/check.c) | Post-parse checks (`type_check_unit`) |
| [emit.c](src/emit.c) | AST → QBE |
| [pkg.c](src/pkg.c) | Package include discovery, search paths, link pragmas |
| [cache.c](src/cache.c) | Content-addressed cache helpers |
| [vendor.c](src/vendor.c) | `modc vendor` (`modc.ini` → `vendor/`) |
| [fmt.c](src/fmt.c) | `modc format` ([docs/modc-format.md](docs/modc-format.md)) |
| [cli.h](src/cli.h) | Shared CLI types (`CliOpts`) and prototypes |
| [main.c](src/main.c) | CLI entry, usage, path/sysinc setup, flag parsing |
| [cli_build.c](src/cli_build.c) | Compile graph, package cache, fold `c_sources`, link |
| [cli_cmd.c](src/cli_cmd.c) | Subcommands (`check`, `emit`, `build`, `run`, `install`, …) |
| [host_os.c](src/host_os.c) / [host_os.h](src/host_os.h) | Paths, dirs, processes (POSIX / Win32) |
| [host/include/](src/host/include/) | Hosted C stubs for `#include` interop |

Larger frontend files (`parse`, `emit`, `pp`, `check`) stay one phase per file, with section banners and prefixes (`da_`, etc.). Only split them when a clear seam appears.

### Core object: `Compiler`

One `Compiler` holds state for a compile: token buffer, type pool, symbol table, macros and include caches, collected functions and globals, package link hints (`c_libs`, `c_sources`, …), and string pool.

User `.mc` files and `#include` headers share the same machinery, with stricter dialect rules applied to user sources (see [docs/interop.md](docs/interop.md)).

## Building and testing

```sh
make          # builds ./modc
make check    # runs package tests (`modc test`) then `modc selftest`
```

- **Selftest corpus:** `test/*_fail.mc`, `test/*_ok.mc`, and `test/*_run.mc`, run with `modc selftest`.
- **Package tests:** `test/*_test.mc` via `modc test`.
- **Optional host checks:** `make check-special` (vendor, cache, format, doc, includes). See [docs/modc-test.md](docs/modc-test.md).
- **Documentation sync:** `modc doc <topic>` serves baked-in text from [src/langdoc.c](src/langdoc.c). When changing language rules or CLI behavior, update both `src/langdoc.c` and the corresponding `docs/*.md` guide.

Shipped stdlib packages live at the repo root: `str/`, `path/`, `fs/`, `os/`, `tty/`, `crash/`, `utf8/`, `term/`, and `net/`.

## Versioning and installs

`modc -V` reports a calendar version `YY.MM.R` (for example `26.11.2`), baked in from the repo-root `VERSION` file at build time. `R` is an incrementing release integer that starts at `0` each month.

- Bump `VERSION` only when cutting an installable release (a tag or published build), not on every local commit. Local rebuilds still invalidate `.pkg.*` artifacts via the driver stamp in `.pkg.meta`.
- `make install` restamps stdlib `.pkg.*` files with the installed driver so cache knobs match `$PREFIX`. If a stdlib package directory is read-only (such as a root-owned install), `modc` may reuse existing `.pkg.mc` / `.pkg.o` when `build.compat` matches (target, traps, schema, OS) even if tool-path knobs differ; it still skips rewriting `.pkg.meta`.
