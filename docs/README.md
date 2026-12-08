# %C documentation

%C (pronounced "mod-C") is a C dialect with the same ABI and linker model as ordinary C. Start with [Installation](installation.md) and the [Quickstart](quickstart.md).

## Start here

| Document | Description |
| -------- | ----------- |
| [Installation](installation.md) | Build and install `modc` on macOS, Linux, and Windows |
| [Quickstart](quickstart.md) | Write and build a first program |
| [CLI reference](cli.md) | `modc` commands, flags, and environment variables |

## Language

| Document | Description |
| -------- | ----------- |
| [Dialect differences](dialect.md) | Control flow, `switch`/`enum`, defined behavior, and rejected C constructs |
| [Stability](stability.md) | Frozen design lines (no generics/closures/…); extension-method policy |
| [Safety](safety.md) | Compile-time contracts, runtime traps, `--release`, limitations |
| [Memory](memory.md) | Pools, `[[provides]]`/`[[releases]]`, slices, escapes, C boundary |
| [Interop](interop.md) | User `.mc` sources versus `#include` headers |
| [Structs](struct.md) | Unified tags, auto-dot, and Plan 9 embeds |
| [Methods](methods.md) | `overload` and receiver methods |
| [Defer](defer.md) | Block-scoped cleanup |
| [Auto](auto.md) | Local type inference and multi-return |
| [Arrays](arrays.md) | Fixed, open, and ranged arrays |
| [Const](const.md) | `const` / `const?` / const string literals |

## Packages and tooling

| Document | Description |
| -------- | ----------- |
| [Packages](packages.md) | Package `#include`, vendoring, and the build cache |
| [str](str.md) | Length-aware `char[..]` string helpers and `cstr_*` C boundaries |
| [path, fs, os, tty, crash](os.md) | Slash paths, file handles, Cmd/Poll, tty, and fatal/panic |
| [net](net.md) | TCP listen / accept / dial (`fs.File` streams) |
| [http](http.md) | Buffered HTTP client (Windows backend experimental) |
| [url](url.md) | HTTP(S) URL parse, resolve, and percent encode/decode |
| [json](json.md) | Pool-backed JSON parse/stringify (lossless numbers) |
| [rand](rand.md) | OS entropy (`getentropy` / `BCryptGenRandom`) |
| [utf8](utf8.md) | Rune decode/encode, navigation, display width, validation |
| [term](term.md) | Alternate screen, Kitty/ANSI keys, paste/resize handlers |
| [`modc format`](modc-format.md) | Source formatting |
| [`modc test`](modc-test.md) | Package test runner |
| [`modc doc`](modc-doc.md) | Docs hub, language topics, shipped guides, package API |

For compiler internals and contributor notes, see [CONTRIBUTING.md](../CONTRIBUTING.md).
