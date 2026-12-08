# %C quickstart

A short walkthrough for writing, building, and testing your first `%C` programs:
hello world, dialect ergonomics, slices and pools, then a local package. For the
full documentation index, see [README.md](README.md).

## Hello, world

Create a directory `helloworld/` and save this as `hello.mc`:

```c
#include <stdio.h>

int main() {
    printf("hello, world\n");
    return 0;
}
```

If `modc` is not installed yet, see [installation.md](installation.md). Build and run it:

```sh
cd helloworld
modc build hello.mc -o hello && ./hello
```

Or compile and run in one temporary step:

```sh
modc run hello.mc
```

For all subcommands, flags, and environment variables (`check`, `emit`, `install`, `clean`, `--release`, `--format=json`), see [cli.md](cli.md).

## Dialect ergonomics

%C uses the `.mc` extension and adds `defer`, `auto` with multi-return tuples, ranged arrays (`T[..]`), `overload`, and Go-style receiver methods on top of standard C:

```c
#include <stdio.h>
#include <stdlib.h>

struct Point {
    double x;
    double y;
};

int main() {
    Point* p = malloc(sizeof(Point));
    if (p == NULL) {
        return 1;
    }
    defer free(p);

    auto (x, y) = make_coords();
    p.x = x; // dot access auto-dereferences pointers
    p.y = y;

    printf("dist2 = %f\n", p.dist2());
    return 0;
}

(double, double) make_coords() {
    return (3.0, 4.0);
}

double (Point* p).dist2() {
    return (p.x * p.x) + (p.y * p.y);
}
```

Notice there are no forward declarations for `make_coords` or `dist2`, no `struct` prefix on `Point*`, and no `->` operator. More on [struct.md](struct.md), [methods.md](methods.md), [auto.md](auto.md), and [defer.md](defer.md).

## Slices, strings, and pools

A `T[..]` is a length-aware view (`ptr` + `len` + `cap`). Indexing is bounds-checked by default; ownership is by convention (like `char*`). String literals bind to `const char[..]`. Include `<str>` for comparisons and splits:

```c
#include <str>
#include <stdio.h>

int main() {
    const char[..] line = "  hello, world\n";
    auto s = line.trim();
    auto (head, tail) = s.split_once(",");
    printf("%.*s / %.*s\n", (int)len(head), ptr(head), (int)len(tail), ptr(tail));
    return 0;
}
```

For short-lived scratch, use a `pool` bump region. Views minted in the pool die with the block (or with `p.reset()` / `p.free()`):

```c
#include <str>
#include <stdio.h>

int main() {
    pool p {
        char[..] msg = {0};
        p.copy(&msg, "req: ");
        p.append(&msg, "ok");
        printf("%s\n", p.cstr(msg)); /* NUL view dies with the pool */
    }
    return 0;
}
```

Heap slices use `alloc`, `reserve` / `push` / `append`, and `release` (or `str_dup` / `str_free`). Details: [arrays.md](arrays.md), [str.md](str.md), [memory.md](memory.md).

## A local package

Packages are directories (or single `.mc` files) brought in with package-aware `#include`. No headers: every non-`static` declaration is part of the public API.

```text
myapp/
  main.mc
  util/
    mod.mc
```

```c
/* util/mod.mc */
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

```c
/* main.mc */
#include "util"

int main() {
    return clamp(50, 0, 10) == 10 ? 0 : 1;
}
```

```sh
cd myapp
modc build -o myapp && ./myapp
```

`static` at file scope is **package-private** (visible to sibling `.mc` files in the same package, hidden from importers). Vendoring, `modc.ini`, and the build cache are covered in [packages.md](packages.md).

## Tooling workflow

%C ships with formatting, documentation, and test commands out of the box:

```sh
modc format hello.mc   # format in place to the canonical style
modc doc str           # inspect API docs for a package
modc test              # run *_test.mc tests in the current project
```

## Where to go next

- **Language & types:** [dialect.md](dialect.md), [struct.md](struct.md), [methods.md](methods.md), [arrays.md](arrays.md), [auto.md](auto.md), [defer.md](defer.md), [const.md](const.md)
- **Safety & memory:** [safety.md](safety.md), [memory.md](memory.md), [interop.md](interop.md)
- **Packages & tools:** [packages.md](packages.md), [cli.md](cli.md), [modc-format.md](modc-format.md), [modc-test.md](modc-test.md), [modc-doc.md](modc-doc.md)
