# %C quickstart

A 5-minute walkthrough for writing, building, and testing your first `%C` program. For the full documentation index, see [README.md](README.md).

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

## A fuller example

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

Notice there are no forward declarations for `make_coords` or `dist2`, no `struct` prefix on `Point*`, and no `->` operator.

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
