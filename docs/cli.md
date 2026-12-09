# `modc` CLI reference

The `modc` driver runs the %C frontend, `modc-qbe`, and your host C compiler/linker. Run `modc help <command>` for command-specific flags.

## Commands

| Command | Purpose |
| ------- | ------- |
| `modc check [options] file...` | Type-check package API surface only (types/signatures/globals; skips bodies — use `build`/`test` for dead-init and contracts) |
| `modc emit [options] file.mc [-o file.qbe]` | Emit QBE IL text without assembling or linking |
| `modc build [options] [file.mc\|dir] [-o prog] [-- cc-args...]` | Compile and link an executable (defaults to current dir, output `build/<dir>`) |
| `modc run [options] [file.mc\|dir] [-- program-args...]` | Build to a temporary binary, run it, and delete it |
| `modc test [options] [dir\|file_test.mc] [-- program-args...]` | Discover and run `*_test.mc` tests (see [modc-test.md](modc-test.md)) |
| `modc selftest [options]` | Run the compiler's in-process corpus tests |
| `modc doc [options] [target]` | View language topics, guides, or package API docs (see [modc-doc.md](modc-doc.md)) |
| `modc format file.mc...` | Format `.mc` files in place (see [modc-format.md](modc-format.md)) |
| `modc vendor [options]` | Sync dependencies from `modc.ini` into `vendor/` (see [packages.md](packages.md)) |
| `modc install [options] [file.mc\|dir] [-o name\|path]` | Build and copy a binary to `$MODC_BIN` (or `~/bin` / `%LOCALAPPDATA%\modc\bin`) |
| `modc clean [options] [path]` | Remove `.pkg.*` build artifacts and `.modc-cache` |
| `modc help [command]` | Show usage for `modc` or a subcommand |

## Common options

| Option | Purpose |
| ------ | ------- |
| `-D, --define NAME[=VALUE]` | Define a preprocessor macro |
| `-I, --include-dir DIR` | Add a C include search path |
| `-M DIR` | Add a `%C` package search path (checked before stdlib) |
| `-F DIR` | Add a macOS framework search path |
| `--no-system-includes` | Omit host system include paths |
| `--release` | Drop or soften runtime safety traps (see [safety.md](safety.md)); unrelated to host `cc` `-O*` flags |
| `--prebuild` | `build` only: produce package artifacts without linking an executable; incompatible with `-o` and linker arguments |
| `--no-pager` | Print `modc doc` guides directly to stdout without `$PAGER` |
| `--color auto\|always\|never` | Control ANSI color on diagnostics (default: `auto`) |
| `--format text\|json` | Format driver and diagnostic stderr output as text or NDJSON |
| `--target host\|windows\|macos\|linux` | Set compilation target |
| `-v, --verbose` | Print invoked `modc-qbe` and `cc` commands |
| `-V, --version` | Print calendar version (`YY.MM.R`) |
| `-h, --help` | Show help |

With `--format=json`, every driver and diagnostic line on `stderr` is a JSON object (`type`, optional `file`/`line`/`col`, `message`), while normal output streams (`emit`, `format`, `doc`) remain unchanged.

**`--release` vs `cc` flags:** Runtime traps follow `--release` only (`runtime_check` off). Arguments after `--` are appended at **final link**, not to the `cc -c` assemble step for QBE output, so `modc build -- -O2` does **not** optimize generated `.mc` code. Default builds keep traps whether or not you pass link-side `cc` args; use `--release` only when you intentionally want production footguns closer to ordinary C. See [safety.md](safety.md#runtime-traps-default-builds).

## Environment variables

| Variable | Purpose |
| -------- | ------- |
| `MODC_PATH` | Extra package search roots (`:`-separated on POSIX, `;`-separated on Windows) |
| `MODC_PKG` | Override the stdlib package root |
| `MODC_INCLUDE` | Override the hosted C stub include directory |
| `MODC_DOCS` | Override the shipped `docs/` directory used by `modc doc guide` |
| `MODC_BIN` | Destination directory for `modc install` |
| `MODC_CC` / `MODC_CXX` | Override host C/C++ compiler (defaults: `$CC`/`cc` and `$CXX`/`c++`) |
| `MODC_QBE` | Path to `modc-qbe` binary |
| `MODC_QBE_TARGET` | Override QBE target name |
| `MODC_WINE` | Wine/CrossOver runner for `--target=windows` on macOS |
| `CX_BOTTLE` | CrossOver bottle name for Windows runs (defaults to `modc-win64` when present) |
| `MODC_SELFTEST_ROOT` | Override working root for `modc selftest` |
