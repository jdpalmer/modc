# Installation

How to install `modc` via Homebrew or build it from source. For the full documentation index, see [README](README.md).

## Homebrew (macOS / Linux)

Install from the tap:

```sh
brew install jdpalmer/tap/modc
```

Upgrade or remove later with:

```sh
brew update && brew upgrade modc
brew uninstall modc
```

Homebrew automatically pulls in `modc-qbe` (the patched QBE backend). You still need a host C compiler on your system (such as Xcode Command Line Tools on macOS, or `clang`/`gcc` on Linux). Verify the install with `modc -V` (which prints the `YY.MM.R` calendar version).

Other package managers (`apt`, Chocolatey, etc.) are not available yet; use the source build instructions below.

## Building from source

### Prerequisites

1. **A host C compiler** (`clang` or `gcc` on macOS/Linux; Visual Studio with Clang on Windows) to build `modc` and link compiled programs.
2. **`modc-qbe`** on your `PATH` (or `MODC_QBE` pointing to the binary). This must be the patched [QBE fork](https://github.com/jdpalmer/qbe), not upstream `qbe`. You can install it with `brew install jdpalmer/tap/modc-qbe` or build that repo and run `make install`.

### macOS / Linux

Clone the repository and build with `make`:

```sh
make          # builds ./modc
make check    # optional: runs `modc test test` and `modc selftest`
```

Install into `/usr/local` (or set `PREFIX`):

```sh
make install
# PREFIX=/opt/modc make install
```

This installs:

```sh
$PREFIX/bin/modc
$PREFIX/lib/modc/VERSION     # CalVer stamp (matches `modc -V`)
$PREFIX/lib/modc/include/    # hosted include stubs (shadow system headers)
$PREFIX/lib/modc/pkg/        # shipped packages
$PREFIX/lib/modc/docs/       # markdown guides (`modc doc guide`)
```

Hosted stubs cover the C library subset (`stdint.h`, `stdio.h`, etc.) plus curated POSIX and thin Win32 headers used by `fs` and `os` (see [interop.md](interop.md)).

Installation does not require libcurl. Programs importing [http](http.md)
need libcurl 7.84.0 or newer on macOS and Linux (the `libcurl.so.4` ABI on
Linux), or the system WinHTTP library on Windows.

An installed `modc` finds its headers and packages relative to its binary (overridable via `MODC_INCLUDE` and `MODC_PKG`). If you're working directly out of a repo checkout, `./modc` uses the repo's own `src/host/include` and package directories instead.

### Windows (VS Clang + nmake)

You will need **Visual Studio** with Desktop C++ and the **Clang/LLVM** component, plus `modc-qbe` built for Windows and on your `PATH`.

Open an **x64 Native Tools** Developer shell and run:

```bat
nmake /f Makefile.msvc
```

TODO: There is no `nmake` install target yet.

TODO: MSYS2 / Git Bash may work with `Makefile`, but this is untested.

## Cross-compiling for Windows (macOS)

To cross-compile Win64 binaries from macOS, you need `x86_64-w64-mingw32-gcc` (`brew install mingw-w64`), `modc-qbe` with `amd64_win` support, and either [CrossOver](https://www.codeweavers.com/) or Homebrew `wine`/`wine64`:

```sh
# One-time setup: 64-bit CrossOver bottle (32-bit bottles cannot run PE32+)
CX=/Applications/CrossOver.app/Contents/SharedSupport/CrossOver/bin
"$CX/cxbottle" --bottle modc-win64 --create --template win10_64 \
	--description "modc Win64 smoke"

modc build --target=windows -o app.exe app.mc
file app.exe   # PE32+ executable (console) x86-64, for MS Windows

modc run --target=windows app.mc
# Or run an existing PE directly under CrossOver:
#   CX_BOTTLE=modc-win64 WINEDEBUG=-all "$CX/wine" ./app.exe
```

You can override defaults with `MODC_CC`, `MODC_QBE_TARGET`, `MODC_WINE`, and `CX_BOTTLE` (defaults to `modc-win64` when present). For Win32 CRT and portable type notes, see [interop.md](interop.md).

## Next steps

Follow [quickstart.md](quickstart.md) to write and build your first `%C` program. If you build CLI tools in `%C` and want to put them on your `PATH` (`$MODC_BIN`, `~/bin`, or `%LOCALAPPDATA%\modc\bin`), `modc install` handles that for local development.
