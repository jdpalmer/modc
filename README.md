<p align="center">
  <img src="logo.svg" alt="%C" width="128" height="128">
</p>

**%C** (pronounced "mod-C") is a **modern dialect of C** with the ergonomics you wish C had: zero overhead, zero FFI, and near-seamless compatibility with your existing headers, libraries, and linker. Get `defer`, type inference, multiple returns, ranged iteration, and checked lifetimes without a runtime or a borrow checker. A beautifully simple language that fits in your head (or the context window of our agentic friends).

## Features

* **Vanilla C** without the cruft: no K&R definitions, digraphs, VLAs, optional annexes, nested ternaries, or comma operators

* **No prototypes or headers** in pure %C: `import` exposes package APIs, functions can appear in any order, and mutual recursion just works; explicit `extern` declarations are available for foreign functions

* **Unified type namespace** (no `struct`/`enum` type prefix needed): `struct Point {…}; Point p;`

* **Function overloading** and **Plan 9-style struct composition** for lightweight polymorphism

* **Go-style receiver syntax**: `(T* r).name(…)`

* **Dot accessors** automatically dereference (no more arrows!)

* **`const` / `const?`** for read-only and passthrough APIs without poisoning callers

* **`auto` type inference** for local variables and multi-return tuple unpacking

* **`defer`** for block-scoped LIFO cleanup

* **Checked lifetimes in `.mc`**: scoped pools, optional ownership annotations, and escape checking (see [memory.md](docs/memory.md))

* **Built-in memory primitives**: `pool p { }` bump regions and heap `T[..]` helpers (`reserve`, `push`, `append`, `release`)

* **Ranged `for` loops**: `for (auto x : expr)` by value, or `for (auto* p : expr)` by pointer

* **Safer `switch` statements**: case ranges (`0 .. 10`), explicit `[[fallthrough]];`, and exhaustive enum checking

* **Multiple return values** for more consistent data/control flow

* **Common C antipatterns rejected by default**: `void*` arithmetic, implicit narrowing, unrelated pointer casts, unsequenced `i = i++`, assignments in conditionals, pointer-primitive unions, and struct-overlay unions

* **Defined behavior where C leaves gaps**: unsigned `char`, fixed numeric widths, and predictable signed overflow (traps by default, wraps with `--release`)

* **Ranged arrays (`T[..]`)**: typed pointer/length views with slicing and ranged iteration

* **Batteries-included tooling** for [packages](docs/packages.md), [docs](docs/modc-doc.md), [formatting](docs/modc-format.md), [testing](docs/modc-test.md), and more

## Anti-Features

* **No GC, borrow checker, or hidden runtime**: uses the host C heap with `defer`, pools, and optional ownership annotations ([memory.md](docs/memory.md)); C headers and raw `T*` pointers stay unchecked by design

* **No built-in concurrency system** (threads, channels, or `async`): use your platform's C libraries directly

* **No OOP or class hierarchy**: uses lightweight struct composition, function overloading, and receiver syntax instead

* **No templates or `_Generic`**: use function overloading where lightweight polymorphism is needed

* **Not a drop-in C replacement**: `.mc` files enforce the stricter %C dialect, while included C headers remain forgiving

## Hello, world

Save this as `hello.mc` (standard C syntax works with the `.mc` extension):

```c
#include <stdio.h>

int main() {
    printf("hello, world\n");
    return 0;
}
```

Once `modc` is [installed](docs/installation.md), build and run it in one line:

```sh
modc build hello.mc -o hello && ./hello
```

Here is a fuller example showing %C's ergonomics in action:

```c
#include <stdio.h>
#include <stdlib.h>

struct Point {
    double x;
    double y;
};

struct Particle {
    Point; // struct composition
    double mass;
};

int main() {
    pool mem {
        Particle[..] particles = mem.alloc(Particle, 100);
        double system_mass = 0;
        for (auto* p : particles) {
            p.randomize(); // Receiver method call
            system_mass += p.mass;
        }
        printf("Particle system created with total mass %f.\n", system_mass);
    }
    return 0;
}

void (Particle* p).randomize() {
    p.x = rand() / (double)RAND_MAX;
    p.y = rand() / (double)RAND_MAX;
    p.mass = dist2(p); // Particle upcasts to Point
}

// Comments before functions are `modc doc` documentation
overload double dist2(double x, double y) {
    return (x * x) + (y * y);
}

overload double dist2(Point* p) {
    return dist2(p.x, p.y); // Dot access through pointers
}
```

## Install

The fastest way to get `modc` on macOS or Linux is via Homebrew:

```sh
brew install jdpalmer/tap/modc
```

For prerequisites, building from source, or Windows instructions, see [installation.md](docs/installation.md).

## Documentation

The `docs/` directory covers everything from writing your first program to memory safety, C interop, and package management. Here are the best starting points (or browse the [full index](docs/README.md)):

| Doc | Topic |
| --- | ----- |
| [Installation](docs/installation.md) | Build and install `modc` |
| [Quickstart](docs/quickstart.md) | Write and build a first program |
| [CLI](docs/cli.md) | Commands, flags, and environment variables |
| [Safety](docs/safety.md) | Contracts, runtime traps, `--release`, limitations |
| [Memory](docs/memory.md) | Pools, ownership, slices, escapes, C boundary |
| [Interop](docs/interop.md) | User `.mc` versus `#include` headers |
| [Packages](docs/packages.md) | `import`, vendoring, and cache |
| [Stability](docs/stability.md) | Design freezes, ABI, and language guarantees |

## Author

Copyright (C) 2026 James Palmer.

Licensed under the [MIT License](LICENSE).
