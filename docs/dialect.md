# Dialect differences (C vs. %C)

%C keeps C's ABI, linker model, and core syntax, while tightening a few parts of C that are error-prone or undefined. Included C headers remain forgiving; these rules apply to `.mc` source files (see [interop.md](interop.md)).

## Control flow

- **Case ranges in `switch`:** `case 0 .. 10:` and `case 'a' .. 'z':` match inclusive ranges.
- **Explicit fallthrough:** `switch` cases do not fall through silently. Use `[[fallthrough]];` when fallthrough is intentional.
- **Exhaustive `enum` switches:** switching on an `enum` value requires handling every enumerator (or providing a `default:` branch).
- **No prototypes needed:** functions in a `.mc` file can be called before they are defined, and mutual recursion works without forward declarations.

## Types and defined behavior

- **`char` is unsigned** in `.mc` code.
- **Unified type namespace:** `struct`, `union`, and `enum` names do not need a tag prefix (`Point p;` instead of `struct Point p;`).
- **Signed overflow:** traps at runtime by default; wraps with two's-complement semantics under `--release` (see [safety.md](safety.md)).
- **Definite assignment:** a local’s declaration is its first bind. Write `T x = expr;` (or `auto x = expr;`) at the point where `expr` is the real value—after early `continue`/`return` is fine. Bare `T x;` is rejected. A placeholder init that every path overwrites before reading (`int w = 0;` … `w = …;`) is also rejected; move the declaration to that first assignment.

## Rejected C constructs

To keep `.mc` code predictable, the compiler rejects several classic C traps and legacy features:

- K&R function definitions, digraphs, VLAs, and optional C annexes
- Comma operators and nested ternary expressions
- `->` in `.mc` code (`.`, i.e. dot access, automatically dereferences pointers)
- Multiple variable declarators on one line (`int a = 1, b = 2;`)
- `void*` pointer arithmetic, indexing raw `T*` or open `T[]` (use `T[..]` or `ranged()`), and `*(p + i)`
- Implicit narrowing conversions and unrelated pointer casts
- Pointer-primitive unions and unions that overlay structs
- Unsequenced modifications (`i = i++`) and assignments inside conditionals (`if (x = 1)`)

For runtime checks and compile-time safety rules, see [safety.md](safety.md) and [memory.md](memory.md).
