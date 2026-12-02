# Type Inference and Multi-Return Tuples

Short rule page for agents: `modc doc auto` (canonical text in
[`src/langdoc.c`](../src/langdoc.c)).

`auto` infers the type of an initialized local variable from its initializer. Multi-return tuples let functions return multiple values without out-pointers, C++ templates, or sum types.

## Type inference with `auto`

`auto` only applies to initialized local variables. The variable gets the exact type of its initializer after standard C array-to-pointer and function-to-pointer decay.

```c
auto n = 3;           /* int */
auto p = malloc(8);   /* void * */
auto q = 1.0;         /* double */
auto s = "hi";        /* const char * (decay); see const.md */
auto cloud = ranged(particles, 100);  /* Particle[..] */
```

`auto` replaces C's old storage-class specifier. To keep ABI boundaries explicit, it is forbidden on function parameters, struct fields, file-scope variables, and return types. Uninitialized declarations (`auto x;`) are rejected. Use `auto` when the initializer's type is obvious; prefer explicit types at API boundaries.

## Multi-return tuples

Functions can return multiple values as positional tuples `(T1, T2, ...)` without defining a struct.

```c
(int, bool) parse(int x) {
    if (x < 0) {
        return (0, false);
    }
    return (x, true);
}

int use() {
    auto (v, ok) = parse(5);
    if (!ok) {
        return -1;
    }
    return v;
}
```

Tuple syntax:

| Tuple Expression | Syntactic Meaning |
| ---------------- | ----------------- |
| `(T1, T2) f(...)` | Declares a function returning a tuple. |
| `return (a, b);` | Constructs and returns a tuple value. |
| `auto (x, y) = f();` | Destructures a returned tuple into inferred local variables. |
| `auto (x, _) = f();` | Ignores a slot; `_` is blank (no local; may repeat). |
| `(T1 x, T2 y) = f();` | Destructures a returned tuple into explicitly typed local variables. |

Tuples lower to unnamed aggregate structs following the target's struct-return ABI, matching the runtime performance of out-pointer parameters.

## Enforcement and declarator rules

Discarding a tuple return value at a call site is allowed by default. Mark the function `[[nodiscard]]` to make discarding it a compile-time error (silence with `(void)parse(1);` or assign the result). Use `_` in a destructuring list to ignore individual slots (`auto (v, _) = parse(1);`). `_` is special only in destructure bindings; elsewhere it is an ordinary identifier.

Multi-declarator statements like `int a, b;` are rejected in user code to enforce single declarations, but `auto (a, b) = f();` is parsed as a single destructuring statement rather than a declarator list. Parameter lists like `int f(int a, int b)` are unaffected.

### Compiler inlining

User source files cannot use `inline` (reserved for imported headers). Instead, the compiler automatically inlines small, simple function bodies at call sites while keeping an exported linker symbol for every function definition.

Functions containing `defer`, `goto` labels, `switch` blocks, or variadic arguments are not inlined. Small aggregate returns (`char[..]`, tuples, small structs) may inline via the same slot-as-result pattern used for hidden return buffers; larger aggregates stay as calls. Inlining is purely an optimization heuristic and does not alter program semantics.

See also the `auto` and multi-return tour in [quickstart.md](quickstart.md).
